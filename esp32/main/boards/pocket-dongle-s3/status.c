/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Link's status on the Pocket-Dongle-S3's 160x80 ST7735 LCD, in place of
// led_status.c: the connection, the network and the tunnel's traffic as
// words and numbers (view.c), a press of BOOT turning the page, and Muse's
// images over them.

#include "led_status.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "identity.h"
#include "link_pairing.h"
#include "muse_local_press.h"
#include "nvs.h"
#include "tunnel_netif.h"
#include "view.h"
#include "wifi_mgr.h"

static const char *TAG = "link.dongle";

// The LCD's wiring and its place in the controller's memory, checked on one
// Pocket-Dongle-S3 0.96 (https://github.com/Mattboxx/RecoveryGateway/pull/76).
#define PIN_SCLK  10
#define PIN_MOSI  11
#define PIN_CS    12
#define PIN_DC    13
#define PIN_RST   14
#define PIN_BL    21   // on when high
#define CLOCK_HZ  (20 * 1000 * 1000)
#define X_OFFSET  1
#define Y_OFFSET  26
#define DMA_BYTES (DONGLE_W * 2 * 8)   // eight rows a transfer
_Static_assert(DONGLE_FRAME_BYTES % DMA_BYTES == 0, "a frame is whole transfers");

#define STEP_MS 100

// What the panel shows now; NOTHING after a transfer that failed part way.
typedef enum { SHOWS_NOTHING, SHOWS_STATUS, SHOWS_PICTURE, SHOWS_SETUP, SHOWS_UPDATE } shows_t;

static spi_device_handle_t s_spi;
static uint8_t *s_dma;
static bool s_ready;

static SemaphoreHandle_t s_lock;   // the panel and everything down to s_page
static shows_t s_shows;
static uint8_t *s_frame;
static uint8_t *s_picture;         // Muse's image, kept while a prompt has the screen
static bool s_image;               // an image is up, not the status
static bool s_picture_new;         // s_picture isn't all on the panel yet
static bool s_arriving;            // a download is drawing an image: draws since the last led_status_draw_done()
static bool s_dismissed;           // BOOT took down the image arriving: the rest of its rows go nowhere
static char s_title[sizeof(((dongle_view_t *)0)->title)];
static uint8_t s_page;
static bool s_flipped;             // the picture is half way round

static TaskHandle_t s_task;
static atomic_int s_state = LED_STATE_BOOT;
static atomic_bool s_update_shown;   // the update's prompt is on the panel (muse_local_press_set_shown)

// The screen task's own.
static dongle_view_t *s_live;    // sampled once a second
static dongle_view_t *s_next;    // what the status would show now
static dongle_view_t *s_drawn;   // what it last showed

// Which way up the picture is, kept across restarts, updates and setup resets: it's how the dongle is plugged in.
#define NVS_SPACE "pocket_dongle"
#define NVS_FLIP  "flip"

// ---- The panel -------------------------------------------------------------------

static esp_err_t send(bool data, const void *bytes, size_t len) {
    memcpy(s_dma, bytes, len);
    gpio_set_level(PIN_DC, data);
    spi_transaction_t t = {.length = len * 8, .tx_buffer = s_dma};
    return spi_device_transmit(s_spi, &t);
}

static esp_err_t command(uint8_t code, const uint8_t *args, size_t n) {
    esp_err_t err = send(false, &code, 1);
    return err == ESP_OK && n ? send(true, args, n) : err;
}

static esp_err_t push_frame(const uint8_t *frame) {
    static const uint8_t columns[] = {0, X_OFFSET, 0, X_OFFSET + DONGLE_W - 1};
    static const uint8_t rows[] = {0, Y_OFFSET, 0, Y_OFFSET + DONGLE_H - 1};
    esp_err_t err = command(0x2a, columns, sizeof(columns));
    if (err == ESP_OK) err = command(0x2b, rows, sizeof(rows));
    if (err == ESP_OK) err = command(0x2c, NULL, 0);
    for (size_t at = 0; err == ESP_OK && at < DONGLE_FRAME_BYTES; at += DMA_BYTES) {
        err = send(true, frame + at, DMA_BYTES);
    }
    return err;
}

// Puts a frame on the panel (s_lock held). True if all of it went out.
static bool show(const uint8_t *frame, shows_t what) {
    static unsigned failures;
    esp_err_t err = push_frame(frame);
    s_shows = err == ESP_OK ? what : SHOWS_NOTHING;
    if (err == ESP_OK) {
        failures = 0;
    } else if (failures++ % 100 == 0) {
        ESP_LOGW(TAG, "LCD write failed: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

// Which corner the picture starts from, with BGR glass. Both ways round the glass sits at the same offsets: what it
// leaves of the controller's 162x132 is the same on every side.
static esp_err_t turn_panel(bool flipped) {
    uint8_t landscape = flipped ? 0xa8 : 0x68;
    return command(0x36, &landscape, 1);
}

static bool saved_flip(void) {
#if CONFIG_HOMEHUB_POCKET_DONGLE_FLIP
    uint8_t flip = 1;
#else
    uint8_t flip = 0;
#endif
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_FLIP, &flip);   // as it was when there's none
        nvs_close(h);
    }
    return flip != 0;
}

static void save_flip(bool flipped) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_SPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, NVS_FLIP, flipped);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "screen rotation not saved: %s", esp_err_to_name(err));
}

static esp_err_t panel_start(void) {
    gpio_config_t pins = {
        .pin_bit_mask = 1ULL << PIN_DC | 1ULL << PIN_RST | 1ULL << PIN_BL,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_set_level(PIN_BL, 0);   // dark until the first frame is in
    esp_err_t err = gpio_config(&pins);
    if (err != ESP_OK) return err;
    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = DMA_BYTES,
    };
    err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) return err;
    spi_device_interface_config_t device = {
        .mode = 0,
        .clock_speed_hz = CLOCK_HZ,
        .spics_io_num = PIN_CS,
        .queue_size = 1,
    };
    err = spi_bus_add_device(SPI2_HOST, &device, &s_spi);
    if (err != ESP_OK) {
        spi_bus_free(SPI2_HOST);
        return err;
    }

    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
    err = command(0x11, NULL, 0);                           // sleep out
    vTaskDelay(pdMS_TO_TICKS(120));
    static const uint8_t rgb565 = 0x05;
    if (err == ESP_OK) err = command(0x3a, &rgb565, 1);
    if (err == ESP_OK) err = turn_panel(s_flipped);
    if (err == ESP_OK) err = command(0x21, NULL, 0);         // inverted: IPS
    if (err == ESP_OK) err = command(0x13, NULL, 0);         // normal mode
    if (err == ESP_OK) err = command(0x29, NULL, 0);         // display on
    return err;
}

// ---- The data --------------------------------------------------------------------

// Once a second: the network, the tunnel's counters and the board.
static void sample(dongle_view_t *v) {
    static int64_t last_us;
    static tunnel_stats_t last;
    int64_t now = esp_timer_get_time();
    if (last_us && now - last_us < 1000000) return;

    tunnel_stats_t stats;
    tunnel_netif_get_stats(&stats);
    if (last_us) {
        // 32-bit counters: the difference is right across a wrap.
        uint32_t from = stats.rx_bytes - last.rx_bytes, to = stats.tx_bytes - last.tx_bytes;
        uint64_t ms = (uint64_t)(now - last_us) / 1000;
        memmove(v->from_kbps, v->from_kbps + 1, sizeof(v->from_kbps) - sizeof(v->from_kbps[0]));
        memmove(v->to_kbps, v->to_kbps + 1, sizeof(v->to_kbps) - sizeof(v->to_kbps[0]));
        v->from_kbps[DONGLE_HISTORY - 1] = (uint32_t)((uint64_t)from * 8 / ms);
        v->to_kbps[DONGLE_HISTORY - 1] = (uint32_t)((uint64_t)to * 8 / ms);
        v->from_bytes += from;
        v->to_bytes += to;
    }
    last = stats;
    last_us = now;

    esp_netif_ip_info_t ip = {0};
    esp_netif_t *netif = wifi_mgr_get_netif();
    int64_t since = wifi_mgr_connected_at_us();
    memset(v->ssid, 0, sizeof(v->ssid));
    v->online = since && netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr
                && wifi_mgr_connected_ssid(v->ssid, sizeof(v->ssid));
    memcpy(v->ip, &ip.ip.addr, sizeof(v->ip));   // network byte order
    wifi_ap_record_t ap;
    v->rssi = v->online && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    v->online_min = v->online ? (uint32_t)((now - since) / 60000000) : 0;
    v->uptime_min = (uint32_t)(now / 60000000);
    size_t total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    size_t unused = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    v->memory_pct = total ? (uint8_t)((uint64_t)(total - unused) * 100 / total) : 0;
}

// ---- The screen task -------------------------------------------------------------

// The update's prompt comes on the panel (shown): a new showing for the prompt asking now, once per prompt and again
// after anything took the panel from it, so a press counts only if its key was seen up after it showed.
static void update_cue(bool shown) {
    static bool was;
    static uint32_t gen;
    uint32_t now = muse_local_press_prompt_gen();
    if (shown && (!was || now != gen)) muse_local_press_light_shown(now);
    gen = now;
    was = shown;
    atomic_store(&s_update_shown, shown);
}

static bool update_shown(void) {
    return atomic_load(&s_update_shown);
}

static bool setup_waiting(void) {
    return atomic_load(&s_state) == LED_STATE_PAIRING_CONFIRM_REQUIRED || link_pairing_confirmation_armed();
}

// Draws the status if what it says has changed (s_lock held). True if the panel shows it.
static bool show_status(void) {
    *s_next = *s_live;
    s_next->state = (uint8_t)atomic_load(&s_state);
    s_next->page = s_page;
    memcpy(s_next->title, s_title, sizeof(s_next->title));
    // What another page shows is no reason to draw this one again.
    if (s_page != DONGLE_PAGE_TRAFFIC) {
        memset(s_next->from_kbps, 0, sizeof(s_next->from_kbps));
        memset(s_next->to_kbps, 0, sizeof(s_next->to_kbps));
    }
    if (s_page != DONGLE_PAGE_DEVICE) {
        s_next->from_bytes = s_next->to_bytes = 0;
        s_next->memory_pct = 0;
        s_next->uptime_min = s_next->online_min = 0;
    }
    if (s_shows == SHOWS_STATUS && !memcmp(s_next, s_drawn, sizeof(*s_next))) return true;
    dongle_draw_page(s_frame, s_next);
    *s_drawn = *s_next;
    return show(s_frame, SHOWS_STATUS);
}

static bool show_prompt(shows_t prompt) {
    if (s_shows == prompt) return true;
    dongle_draw_prompt(s_frame, prompt == SHOWS_UPDATE);
    return show(s_frame, prompt);
}

static bool show_picture(void) {
    if (s_shows == SHOWS_PICTURE && !s_picture_new) return true;
    s_picture_new = !show(s_picture, SHOWS_PICTURE);
    return !s_picture_new;
}

static void screen_step(void) {
    // Which prompt has the screen, never both: one that's up keeps it until it's over, and the other waits behind it,
    // unshown, so a press under one is never the other's. Both at once: the update's. As matrix_status.c.
    static bool setup_cue, update_cue_on;
    static bool presented;   // Link knows its prompt is on the panel
    bool setup = setup_waiting();
    bool updating = muse_local_press_prompting();
    if (!(setup_cue && setup) && !(update_cue_on && updating)) {
        update_cue_on = updating;
        setup_cue = setup && !updating;
    }

    sample(s_live);
    bool ok;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (update_cue_on) {
        ok = show_prompt(SHOWS_UPDATE);
    } else if (setup_cue) {
        ok = show_prompt(SHOWS_SETUP);
    } else if (s_image) {
        ok = show_picture();
    } else {
        ok = show_status();
    }
    xSemaphoreGive(s_lock);

    // A prompt takes its press only once all of it is on the panel.
    if (presented && !(ok && setup_cue)) {
        if (setup) link_pairing_prompt_hidden();
        presented = false;
    }
    if (ok && setup_cue) {
        link_pairing_prompt_presented();
        presented = true;
    }
    update_cue(ok && update_cue_on);
}

static void screen_task(void *arg) {
    (void)arg;
    while (1) {
        screen_step();
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(STEP_MS));
    }
}

static void wake_task(void) {
    if (s_task) xTaskNotifyGive(s_task);
}

// ---- led_status.h ----------------------------------------------------------------

bool led_status_init(void) {
    // Set first: a screen that fails to start never shows a prompt, so no press confirms one.
    link_pairing_set_late_prompt();
    muse_local_press_set_shown(update_shown);
    s_lock = xSemaphoreCreateMutex();
    s_dma = heap_caps_malloc(DMA_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_frame = heap_caps_calloc(1, DONGLE_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    s_picture = heap_caps_calloc(1, DONGLE_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    s_live = heap_caps_calloc(3, sizeof(*s_live), MALLOC_CAP_SPIRAM);
    if (!s_lock || !s_dma || !s_frame || !s_picture || !s_live) {
        ESP_LOGE(TAG, "LCD unavailable: out of memory");
        return false;
    }
    s_next = s_live + 1;
    s_drawn = s_live + 2;
    s_live->no_token = !identity_sdk_token();   // setting one restarts the board
    s_flipped = saved_flip();
    esp_err_t err = panel_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LCD unavailable: %s", esp_err_to_name(err));
        return false;
    }
    show_status();   // the task isn't running yet
    gpio_set_level(PIN_BL, 1);
    if (xTaskCreate(screen_task, "screen", 4096, NULL, 1, &s_task) != pdPASS) return false;
    s_ready = true;
    ESP_LOGI(TAG, "LED status ready: 160x80 ST7735");
    return true;
}

void led_status_set_state(led_state_t state) {
    atomic_store(&s_state, (int)state);
    wake_task();
}

void led_status_set_title(const char *title) {
    if (!s_ready) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(s_title, 0, sizeof(s_title));
    snprintf(s_title, sizeof(s_title), "%s", title ? title : "");
    xSemaphoreGive(s_lock);
    wake_task();
}

void led_status_next_page(void) {
    if (!s_ready) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_image) {
        s_image = false;             // back to the page the image covered
        s_dismissed = s_arriving;    // and the rest of one still arriving stays down
    } else {
        s_page = (uint8_t)((s_page + 1) % DONGLE_PAGES);
    }
    xSemaphoreGive(s_lock);
    wake_task();
}

void led_status_flip(void) {
    if (!s_ready) return;
    // Not under a prompt: what it asks stays as it was shown.
    if (setup_waiting() || muse_local_press_prompting()) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = turn_panel(!s_flipped);
    if (err == ESP_OK) s_flipped = !s_flipped;
    bool flipped = s_flipped;
    s_shows = SHOWS_NOTHING;   // all of it is drawn again, this way round
    xSemaphoreGive(s_lock);
    wake_task();
    if (err == ESP_OK) {
        save_flip(flipped);
        ESP_LOGI(TAG, "screen turned %s", flipped ? "half way round" : "back");
    } else {
        ESP_LOGW(TAG, "screen not turned: %s", esp_err_to_name(err));
    }
}

// ---- Images (display.draw_url, display.draw_file) ----------------------------------

bool led_status_display_info(int *width, int *height) {
    if (!s_ready) return false;
    *width = DONGLE_W;
    *height = DONGLE_H;
    return true;
}

int led_status_display_bits(void) {
    return s_ready ? 16 : 0;
}

bool led_status_draw_rect(int x, int y, int w, int h, const uint16_t *pixels) {
    if (!s_ready || !pixels || x < 0 || y < 0 || w <= 0 || h <= 0 || w > DONGLE_W - x || h > DONGLE_H - y) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_arriving = true;
    // The rest of an image BOOT took down isn't a new one: it goes nowhere until the download ends.
    if (!s_dismissed) {
        if (!s_image) {
            s_image = true;
            memset(s_picture, 0, DONGLE_FRAME_BYTES);
        }
        for (int row = 0; row < h; row++) {
            memcpy(s_picture + 2 * ((y + row) * DONGLE_W + x), (const uint8_t *)pixels + 2 * row * w, 2 * (size_t)w);
        }
        s_picture_new = true;
    }
    xSemaphoreGive(s_lock);
    return true;
}

bool led_status_draw_done(void) {
    if (!s_ready) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    // The download is over. An image taken down part way never showed whole.
    bool ok = !s_dismissed;
    s_arriving = s_dismissed = false;
    // A prompt keeps the screen: the image follows once it's over (screen_step).
    bool prompt = s_shows == SHOWS_SETUP || s_shows == SHOWS_UPDATE || setup_waiting() || muse_local_press_prompting();
    if (ok && s_image && !prompt) ok = show_picture();
    xSemaphoreGive(s_lock);
    return ok;
}

void led_status_show_animation(void) {
    if (!s_ready) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_image = false;
    xSemaphoreGive(s_lock);
    wake_task();
}
