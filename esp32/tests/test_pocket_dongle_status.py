# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""The Pocket-Dongle-S3's status screen (main/boards/pocket-dongle-s3) on the
host, against a fake ST7735: what reaches the panel, the pages, the tunnel's
rates, Muse's images, and when a prompt on it takes a press."""

import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # its helpers, also when run from esp32/ as tests.<module>
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "main/boards/pocket-dongle-s3"

FAKES = {
    "esp_err.h": """#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
const char *esp_err_to_name(esp_err_t err);
""",
    "esp_log.h": """#pragma once
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW ESP_LOGE
#define ESP_LOGI ESP_LOGE
""",
    "esp_timer.h": "#pragma once\n#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
    "esp_heap_caps.h": """#pragma once
#include <stddef.h>
#define MALLOC_CAP_DMA 1
#define MALLOC_CAP_INTERNAL 2
#define MALLOC_CAP_SPIRAM 4
void *heap_caps_malloc(size_t n, unsigned caps);
void *heap_caps_calloc(size_t n, size_t size, unsigned caps);
size_t heap_caps_get_total_size(unsigned caps);
size_t heap_caps_get_free_size(unsigned caps);
""",
    "esp_netif.h": """#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct esp_netif esp_netif_t;
typedef struct { struct { uint32_t addr; } ip, netmask, gw; } esp_netif_ip_info_t;
esp_err_t esp_netif_get_ip_info(esp_netif_t *netif, esp_netif_ip_info_t *info);
""",
    "esp_wifi.h": """#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct { int8_t rssi; } wifi_ap_record_t;
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap);
""",
    "lwip/ip4_addr.h": "#pragma once\n#include <stdint.h>\ntypedef struct ip4_addr { uint32_t addr; } ip4_addr_t;\n",
    "cJSON.h": "#pragma once\ntypedef struct cJSON cJSON;\n",   # link_pairing.h's, unused here
    "nvs.h": """#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef int nvs_handle_t;
#define NVS_READONLY 0
#define NVS_READWRITE 1
esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *out);
esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out);
esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value);
esp_err_t nvs_commit(nvs_handle_t h);
void nvs_close(nvs_handle_t h);
""",
    "driver/gpio.h": """#pragma once
#include <stdint.h>
#include "esp_err.h"
#define GPIO_MODE_OUTPUT 2
typedef struct { uint64_t pin_bit_mask; int mode; } gpio_config_t;
esp_err_t gpio_config(const gpio_config_t *c);
esp_err_t gpio_set_level(int pin, uint32_t level);
""",
    "driver/spi_master.h": """#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define SPI2_HOST 1
#define SPI_DMA_CH_AUTO 3
typedef struct fake_spi *spi_device_handle_t;
typedef struct { int mosi_io_num, miso_io_num, sclk_io_num, quadwp_io_num, quadhd_io_num, max_transfer_sz; }
    spi_bus_config_t;
typedef struct { int mode, clock_speed_hz, spics_io_num, queue_size; } spi_device_interface_config_t;
typedef struct { size_t length; const void *tx_buffer; } spi_transaction_t;
esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *c, int dma);
esp_err_t spi_bus_add_device(int host, const spi_device_interface_config_t *c, spi_device_handle_t *out);
esp_err_t spi_bus_free(int host);
esp_err_t spi_device_transmit(spi_device_handle_t d, spi_transaction_t *t);
""",
    "freertos/FreeRTOS.h": "#pragma once\n#include <stdint.h>\n#define pdTRUE 1\n#define pdPASS 1\n"
                           "#define portMAX_DELAY 0xffffffffu\n#define pdMS_TO_TICKS(x) (x)\n",
    "freertos/task.h": "#pragma once\ntypedef void *TaskHandle_t;\nvoid vTaskDelay(unsigned ticks);\n"
                       "int xTaskCreate(void (*f)(void *), const char *n, int stack, void *arg, int prio, void *out);\n"
                       "void xTaskNotifyGive(void *t);\nuint32_t ulTaskNotifyTake(int clear, unsigned ticks);\n",
    "freertos/semphr.h": "#pragma once\ntypedef void *SemaphoreHandle_t;\nvoid *xSemaphoreCreateMutex(void);\n"
                         "int xSemaphoreTake(void *m, unsigned wait);\nvoid xSemaphoreGive(void *m);\n",
}

HARNESS = r"""
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
#include "view.c"
#undef GREEN
#undef RED
#undef BLUE
#include "status.c"

// ---- The fake board ------------------------------------------------------------

static uint8_t ram[132][162][2];   // the ST7735's memory, as the glass shows it with MADCTL 0x68
static uint8_t madctl;
static int nvs_flip = -1, nvs_writes, nvs_handles;   // -1: nothing saved
static bool nvs_broken;
static int col0, col1, row0, row1, cx, cy, half;
static uint8_t cmd, args[8];
static int nargs, dc, backlight, fail_after = -1;
static unsigned transfers, frames;
static bool locked, no_spi;

const char *esp_err_to_name(esp_err_t e) { (void)e; return "err"; }
esp_err_t gpio_config(const gpio_config_t *c) {
    assert(c->pin_bit_mask == (1ULL << 13 | 1ULL << 14 | 1ULL << 21));
    return ESP_OK;
}
esp_err_t gpio_set_level(int pin, uint32_t level) {
    if (pin == 13) dc = (int)level;
    if (pin == 21) backlight = (int)level;
    return ESP_OK;
}
esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *c, int dma) {
    (void)host; (void)dma;
    assert(c->sclk_io_num == 10 && c->mosi_io_num == 11);
    return no_spi ? ESP_FAIL : ESP_OK;
}
esp_err_t spi_bus_add_device(int host, const spi_device_interface_config_t *c, spi_device_handle_t *out) {
    (void)host;
    assert(c->spics_io_num == 12);
    *out = (spi_device_handle_t)&ram;
    return ESP_OK;
}
esp_err_t spi_bus_free(int host) { (void)host; return ESP_OK; }
esp_err_t spi_device_transmit(spi_device_handle_t d, spi_transaction_t *t) {
    (void)d;
    if (fail_after == 0) return ESP_FAIL;
    if (fail_after > 0) fail_after--;
    transfers++;
    const uint8_t *b = t->tx_buffer;
    size_t n = t->length / 8;
    if (!dc) {
        assert(n == 1);
        cmd = b[0];
        nargs = 0;
        if (cmd == 0x2c) { cx = col0; cy = row0; half = 0; }
        return ESP_OK;
    }
    if (cmd != 0x2c) {
        for (size_t i = 0; i < n; i++) args[nargs++] = b[i];
        if (cmd == 0x36) { madctl = args[0]; assert(madctl == 0x68 || madctl == 0xa8); }
        if (cmd == 0x2a) { col0 = args[1]; col1 = args[3]; }
        if (cmd == 0x2b) { row0 = args[1]; row1 = args[3]; }
        return ESP_OK;
    }
    for (size_t i = 0; i < n; i++) {
        assert(cy <= row1 && cx <= col1);
        bool turned = madctl == 0xa8;
        ram[turned ? 131 - cy : cy][turned ? 161 - cx : cx][half] = b[i];
        if ((half ^= 1) == 0 && ++cx > col1) { cx = col0; if (++cy > row1) frames++; }
    }
    return ESP_OK;
}
esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *out) {
    assert(!strcmp(ns, "pocket_dongle") && !locked);
    if (nvs_broken || (mode == NVS_READONLY && nvs_flip < 0)) return ESP_FAIL;
    *out = 7;
    nvs_handles++;
    return ESP_OK;
}
esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out) {
    assert(h == 7 && !strcmp(key, "flip"));
    *out = (uint8_t)nvs_flip;
    return ESP_OK;
}
esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value) {
    assert(h == 7 && !strcmp(key, "flip"));
    nvs_flip = value;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { assert(h == 7); nvs_writes++; return ESP_OK; }
void nvs_close(nvs_handle_t h) { assert(h == 7); nvs_handles--; }
void *heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return malloc(n); }
void *heap_caps_calloc(size_t n, size_t size, unsigned caps) { (void)caps; return calloc(n, size); }
size_t heap_caps_get_total_size(unsigned caps) { (void)caps; return 400; }
size_t heap_caps_get_free_size(unsigned caps) { (void)caps; return 100; }
void vTaskDelay(unsigned t) { (void)t; }
int xTaskCreate(void (*f)(void *), const char *n, int s, void *a, int p, void *out) {
    (void)n; (void)s; (void)a; (void)p;
    assert(f == screen_task);
    *(void **)out = (void *)1;
    return pdPASS;
}
void xTaskNotifyGive(void *t) { (void)t; }
uint32_t ulTaskNotifyTake(int c, unsigned t) { (void)c; (void)t; return 0; }
void *xSemaphoreCreateMutex(void) { return (void *)1; }
int xSemaphoreTake(void *m, unsigned w) { (void)m; (void)w; assert(!locked); locked = true; return 1; }
void xSemaphoreGive(void *m) { (void)m; assert(locked); locked = false; }

static int64_t now_us = 5000000, wifi_since;
static tunnel_stats_t tunnel;
int64_t esp_timer_get_time(void) { return now_us; }
void tunnel_netif_get_stats(tunnel_stats_t *out) { *out = tunnel; }
esp_netif_t *wifi_mgr_get_netif(void) { return (esp_netif_t *)1; }
int64_t wifi_mgr_connected_at_us(void) { return wifi_since; }
bool wifi_mgr_connected_ssid(char *ssid, size_t cap) { snprintf(ssid, cap, "Home Wi-Fi"); return wifi_since != 0; }
esp_err_t esp_netif_get_ip_info(esp_netif_t *n, esp_netif_ip_info_t *info) {
    (void)n;
    static const uint8_t ip[4] = {192, 168, 1, 42};
    memcpy(&info->ip.addr, ip, 4);
    return ESP_OK;
}
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap) { ap->rssi = -58; return ESP_OK; }

static const char *sdk_token;
const char *identity_sdk_token(void) { return sdk_token; }

static bool late, armed, updating;
static unsigned presented_n, hidden_n, cues_n;
static uint32_t gen = 1;
static bool (*update_on_show)(void);
void link_pairing_set_late_prompt(void) { late = true; }
bool link_pairing_confirmation_armed(void) { return armed; }
// What a press relies on: the whole prompt is on the panel when it's reported.
static uint8_t want[DONGLE_FRAME_BYTES];
static bool panel_is(const uint8_t *frame);
// The frame on the glass half way round from where it started.
static bool panel_is_turned(const uint8_t *frame) {
    static uint8_t turned[DONGLE_FRAME_BYTES];
    for (int i = 0; i < DONGLE_W * DONGLE_H; i++) {
        memcpy(turned + 2 * i, frame + DONGLE_FRAME_BYTES - 2 - 2 * i, 2);
    }
    return panel_is(turned);
}
static bool panel_is(const uint8_t *frame) {
    for (int y = 0; y < DONGLE_H; y++) {
        for (int x = 0; x < DONGLE_W; x++) {
            if (memcmp(ram[26 + y][1 + x], frame + 2 * (y * DONGLE_W + x), 2)) return false;
        }
    }
    return true;
}
static bool panel_prompts(bool update) { dongle_draw_prompt(want, update); return panel_is(want); }
void link_pairing_prompt_presented(void) { assert(!locked && panel_prompts(false)); presented_n++; }
void link_pairing_prompt_hidden(void) { hidden_n++; }
bool muse_local_press_prompting(void) { return updating; }
uint32_t muse_local_press_prompt_gen(void) { return gen; }
void muse_local_press_light_shown(uint32_t g) { assert(g == gen && panel_prompts(true)); cues_n++; }
void muse_local_press_set_shown(bool (*f)(void)) { update_on_show = f; }

static void second(void) { now_us += 1000000; screen_step(); }

static void write_ppm(const char *dir, const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    assert(f);
    fprintf(f, "P6\n%d %d\n255\n", DONGLE_W, DONGLE_H);
    for (int y = 0; y < DONGLE_H; y++) {
        for (int x = 0; x < DONGLE_W; x++) {
            unsigned px = ram[26 + y][1 + x][0] << 8 | ram[26 + y][1 + x][1];
            fputc((int)((px >> 11) * 255 / 31), f);
            fputc((int)((px >> 5 & 63) * 255 / 63), f);
            fputc((int)((px & 31) * 255 / 31), f);
        }
    }
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "token")) {
        sdk_token = "mgst_x";
        assert(led_status_init() && !s_live->no_token);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "no-panel")) {
        no_spi = true;
        assert(!led_status_init() && late && update_on_show && !update_on_show() && !backlight);
        int w, h;
        static const uint16_t px = 0;
        assert(!led_status_display_info(&w, &h) && led_status_display_bits() == 0);
        assert(!led_status_draw_rect(0, 0, 1, 1, &px) && !led_status_draw_done());
        led_status_set_state(LED_STATE_ERROR);
        led_status_set_title("x");
        led_status_next_page();
        led_status_flip();
        led_status_show_animation();
        assert(nvs_writes == 0);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "flipped")) {   // as it was left before the restart
        nvs_flip = 1;
        assert(led_status_init() && madctl == 0xa8 && panel_is_turned(s_frame) && nvs_writes == 0 && !nvs_handles);
        led_status_flip();
        screen_step();
        assert(madctl == 0x68 && panel_is(s_frame) && nvs_flip == 0 && nvs_writes == 1 && !nvs_handles);
        return 0;
    }
    const char *shots = argc > 1 ? argv[1] : NULL;

    // Every status fits, at the size it's drawn.
    for (unsigned i = 0; i < sizeof(STATES) / sizeof(STATES[0]); i++) {
        char text[48];
        assert(STATES[i].text && strlen(STATES[i].text) < sizeof(text));
        strcpy(text, STATES[i].text);
        for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) assert(text_width(line, 2) <= DONGLE_W);
    }
    assert(text_width("255.255.255.255", 1) <= DONGLE_W && text_width("192.168.188.200", 2) <= DONGLE_W);
    char out[24];
    format_rate(out, sizeof(out), 999);      assert(!strcmp(out, "999 kb/s"));
    format_rate(out, sizeof(out), 12345);    assert(!strcmp(out, "12.3 Mb/s"));
    format_bytes(out, sizeof(out), 0);       assert(!strcmp(out, "0.0 KB"));
    format_bytes(out, sizeof(out), 999999);  assert(!strcmp(out, "999.9 KB"));
    format_bytes(out, sizeof(out), 1000000); assert(!strcmp(out, "1.0 MB"));
    format_bytes(out, sizeof(out), UINT64_MAX);
    format_minutes(out, sizeof(out), 1500);  assert(!strcmp(out, "1d 1h"));

    // A name's other characters, whole or cut short, are one '?' each.
    const char *name = "\xc3\xa9\xf0\x9f\x98\x80z\xe2\x82";
    assert(next_char(&name) == '?' && next_char(&name) == '?' && next_char(&name) == 'z');
    assert(next_char(&name) == '?' && !*name);

    // Start: dark until the first frame is in.
    assert(led_status_init() && late && backlight == 1 && frames == 1);
    assert(col0 == 1 && col1 == 160 && row0 == 26 && row1 == 105);
    int w, h;
    assert(led_status_display_info(&w, &h) && w == 160 && h == 80 && led_status_display_bits() == 16);

    // The status is drawn when it changes, and only then.
    wifi_since = now_us;
    led_status_set_title("Molly");
    led_status_set_state(LED_STATE_WS_CONNECTED);
    tunnel.rx_bytes = UINT32_MAX - 999;
    second();
    assert(s_live->online && s_live->ip[3] == 42 && s_live->rssi == -58 && s_live->memory_pct == 75);
    if (shots) write_ppm(shots, "home");
    unsigned before = transfers;
    tunnel.rx_bytes += 125000;   // wraps
    tunnel.tx_bytes += 2500;
    second();
    assert(transfers == before);   // traffic isn't on this page
    assert(s_live->from_kbps[DONGLE_HISTORY - 1] == 1000 && s_live->to_kbps[DONGLE_HISTORY - 1] == 20);
    assert(s_live->from_bytes == 125000 && s_live->to_bytes == 2500);
    for (int i = 0; i < 158; i++) {
        tunnel.rx_bytes += (uint32_t)(i * 7919 % 90 * (i % 40 > 12) * 3000);
        tunnel.tx_bytes += (uint32_t)(i * 104729 % 50 * 800);
        second();
    }

    // No SDK token: said wherever setup waits for pairing, and nowhere else.
    assert(s_live->no_token);
    static const led_state_t waits[] = {
        LED_STATE_SETUP_IDLE, LED_STATE_BLE_ADVERTISING, LED_STATE_UNPAIRED, LED_STATE_DEVICE_RELINK_NEEDED,
    };
    uint8_t needed[DONGLE_FRAME_BYTES];
    for (unsigned i = 0; i < sizeof(waits) / sizeof(waits[0]); i++) {
        s_live->no_token = true;
        led_status_set_state(waits[i]);
        screen_step();
        if (i == 0) memcpy(needed, s_frame, sizeof(needed));
        assert(panel_is(needed));
        s_live->no_token = false;   // the state's own words
        screen_step();
        assert(!panel_is(needed));
    }
    s_live->no_token = true;
    led_status_set_state(LED_STATE_SETUP_IDLE);
    screen_step();
    if (shots) write_ppm(shots, "token");
    assert(text_width("SDK token", 2) <= DONGLE_W && text_width("Send it over USB from the", 1) <= DONGLE_W);
    for (int state = 0; state < (int)(sizeof(STATES) / sizeof(STATES[0])); state++) {
        bool wait = false;
        for (unsigned i = 0; i < sizeof(waits) / sizeof(waits[0]); i++) wait |= (int)waits[i] == state;
        led_status_set_state((led_state_t)state);
        if (state == LED_STATE_PAIRING_CONFIRM_REQUIRED) continue;   // the prompt's
        screen_step();
        assert(panel_is(needed) == wait);
    }
    led_status_set_state(LED_STATE_WS_CONNECTED);
    screen_step();

    // BOOT turns the pages, and comes round.
    uint8_t home[DONGLE_FRAME_BYTES];
    memcpy(home, s_frame, sizeof(home));
    led_status_next_page();
    screen_step();
    assert(s_drawn->page == DONGLE_PAGE_TRAFFIC && panel_is(s_frame) && !panel_is(home));
    if (shots) write_ppm(shots, "traffic");
    led_status_next_page();
    screen_step();
    assert(s_drawn->page == DONGLE_PAGE_DEVICE);
    if (shots) write_ppm(shots, "device");
    led_status_next_page();
    screen_step();
    assert(panel_is(home));

    // An image: bounds, its bytes as sent, and two ways back.
    static uint8_t px[DONGLE_FRAME_BYTES];
    for (size_t i = 0; i < sizeof(px); i++) px[i] = (uint8_t)(i * 31);
    const uint16_t *pixels = (const uint16_t *)px;
    assert(!led_status_draw_rect(0, 0, 161, 1, pixels) && !led_status_draw_rect(-1, 0, 1, 1, pixels));
    assert(!led_status_draw_rect(1, 0, 160, 1, pixels) && !led_status_draw_rect(0, 80, 1, 1, pixels));
    assert(led_status_draw_rect(0, 0, 160, 80, pixels) && led_status_draw_done() && panel_is(px));
    before = transfers;
    second();
    assert(transfers == before);
    led_status_next_page();   // the page it covered, not the next
    screen_step();
    assert(panel_is(home));
    assert(led_status_draw_rect(0, 0, 160, 80, pixels) && led_status_draw_done() && panel_is(px));
    led_status_show_animation();
    screen_step();
    assert(panel_is(home));
    // Taken down while it arrives, in image_fetch's four-row bands: the rest of its rows go nowhere, not into a
    // picture of their own, and it isn't reported shown. The next image is whole again.
    static uint8_t part[DONGLE_FRAME_BYTES];
    memcpy(part, px, DONGLE_FRAME_BYTES / 2);
    for (int y = 0; y < 40; y += 4) {
        assert(led_status_draw_rect(0, y, 160, 4, pixels + y * 160));
        screen_step();
    }
    assert(panel_is(part));
    led_status_next_page();
    screen_step();
    assert(panel_is(home));
    for (int y = 40; y < 80; y += 4) {
        assert(led_status_draw_rect(0, y, 160, 4, pixels + y * 160));
        screen_step();
        assert(panel_is(home));
    }
    assert(!led_status_draw_done() && panel_is(home));
    led_status_show_animation();   // as image_fetch does then
    screen_step();
    assert(panel_is(home));
    for (int y = 0; y < 80; y += 4) assert(led_status_draw_rect(0, y, 160, 4, pixels + y * 160));
    assert(led_status_draw_done() && panel_is(px));
    led_status_next_page();
    screen_step();
    assert(panel_is(home));
    fail_after = 5;
    assert(led_status_draw_rect(0, 0, 160, 80, pixels) && !led_status_draw_done());
    fail_after = -1;
    screen_step();            // sent again
    assert(panel_is(px));

    // Two taps turn it, whatever it shows, and keep it turned; the page stays.
    assert(madctl == 0x68 && nvs_writes == 0);
    led_status_flip();
    screen_step();
    assert(madctl == 0xa8 && nvs_flip == 1 && panel_is_turned(px));
    led_status_show_animation();
    screen_step();
    assert(panel_is_turned(home));
    fail_after = 0;            // a turn that doesn't reach the panel isn't kept
    led_status_flip();
    fail_after = -1;
    screen_step();
    assert(madctl == 0xa8 && nvs_flip == 1 && nvs_writes == 1 && panel_is_turned(home));
    nvs_broken = true;         // turns even when it can't be saved
    led_status_flip();
    screen_step();
    nvs_broken = false;
    assert(madctl == 0x68 && panel_is(home) && nvs_writes == 1 && !nvs_handles);
    armed = true;              // not under a prompt
    led_status_flip();
    armed = false;
    updating = true;
    led_status_flip();
    updating = false;
    assert(madctl == 0x68 && nvs_writes == 1);
    assert(led_status_draw_rect(0, 0, 160, 80, pixels) && led_status_draw_done() && panel_is(px));

    // Link's prompt: over the image, and it takes a press only once all of it is on the panel.
    armed = true;
    fail_after = 6;
    screen_step();
    assert(presented_n == 0);
    fail_after = -1;
    screen_step();
    assert(presented_n == 1);
    if (shots) write_ppm(shots, "confirm");
    before = transfers;
    screen_step();
    assert(presented_n == 2 && transfers == before);
    // An image that comes in meanwhile waits behind it.
    px[0] ^= 0xff;
    assert(led_status_draw_rect(0, 0, 160, 80, pixels) && led_status_draw_done() && panel_prompts(false));
    // So does an update's prompt: a press here is never its.
    updating = true;
    screen_step();
    assert(presented_n == 3 && cues_n == 0 && !update_on_show() && panel_prompts(false));
    // It gets the screen once Link's is over, and Link's next one waits in turn.
    armed = false;
    screen_step();
    assert(cues_n == 1 && update_on_show() && panel_prompts(true));
    if (shots) write_ppm(shots, "update");
    led_status_set_state(LED_STATE_PAIRING_CONFIRM_REQUIRED);
    screen_step();
    assert(presented_n == 3 && cues_n == 1 && panel_prompts(true));
    gen++;                    // another update prompt straight after
    screen_step();
    assert(cues_n == 2);
    updating = false;
    screen_step();
    assert(presented_n == 4 && !update_on_show() && panel_prompts(false));
    // Both start together: the update's.
    led_status_set_state(LED_STATE_WS_CONNECTED);
    screen_step();
    assert(panel_is(px));     // the image that waited
    updating = armed = true;
    screen_step();
    assert(presented_n == 4 && update_on_show() && panel_prompts(true));
    updating = armed = false;
    led_status_show_animation();
    screen_step();
    assert(panel_is(home) && !update_on_show());

    if (shots) {
        led_status_set_state(LED_STATE_DEVICE_WAITING_UNLOCK);
        screen_step();
        write_ppm(shots, "unlock");
        led_status_set_title("A very long agent name that cannot fit");
        led_status_set_state(LED_STATE_WS_DISCONNECTED);
        wifi_since = 0;
        second();
        write_ppm(shots, "reconnecting");
    }
    return 0;
}
"""


class PocketDongleStatusTest(unittest.TestCase):
    def test_screen(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            for name, text in FAKES.items():
                path = tmp / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)
            (tmp / "harness.c").write_text(HARNESS)
            result = subprocess.run(
                [*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                 *sanitizer_flags(), "-DCONFIG_HOMEHUB_LED_BACKEND_POCKET_DONGLE_ST7735=1",
                 '-DCONFIG_HOMEHUB_BUTTON_LABEL="BOOT"',
                 "-I", str(tmp), "-I", str(BOARD), "-I", str(ROOT / "main"),
                 "-I", str(ROOT / "components/muse_restart/include"),
                 str(tmp / "harness.c"), str(ROOT / "main/pixel_font.c"), "-o", str(tmp / "harness")],
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            # POCKET_DONGLE_SHOTS=<directory> keeps the pages as PPM images.
            for args in (os.environ.get("POCKET_DONGLE_SHOTS", "").split(), ["no-panel"], ["token"], ["flipped"]):
                run = subprocess.run([str(tmp / "harness"), *args], capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, f"{args}\n{run.stderr}")


if __name__ == "__main__":
    unittest.main()
