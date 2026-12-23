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

/*
 * Waveshare ESP32-S3-Touch-LCD-3.5B-C: ESP32-S3R8 (16 MB flash, 8 MB octal
 * PSRAM), 3.5" 320x480 AXS15231B QSPI LCD run portrait with the controller's
 * capacitive touch on I2C (0x3B), ES8311 codec with mic and speaker, AXP2101
 * PMIC, TCA9554 I/O expander (P1 = panel reset), BOOT on GPIO0, OV5640
 * camera (unused), native USB-Serial-JTAG. NOT the non-B 3.5 (ST7796/FT6336).
 *
 * Pins, expander reset pulse, I2S and panel init table (verbatim, plus DISPON:
 * see s_lcd_init): Waveshare's vendor
 * repo waveshareteam/ESP32-S3-Touch-LCD-3.5B, examples/esp-idf/01_factory
 * (components/esp_bsp: bsp_display, bsp_touch, bsp_es8311, bsp_i2c;
 * main/main.cpp io_expander_init). QSPI CS12 SCLK5 D0-3=1,2,3,4 BL6, 40 MHz;
 * I2C SDA8 SCL7; I2S MCLK44 BCLK13 WS15 DOUT16 DIN14, codec PA pin NC.
 * PMIC rail sequence follows the non-B board file (same AXP2101 + codec/panel
 * rails; vendor factory enables ALDO1/BLDO1/BLDO2 among others).
 * QSPI row-address quirk and full-frame direct-mode flush: as on the Guition
 * JC3248W535 board (same controller); touch record parsing likewise.
 * Built, not yet run on hardware.
 */
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_audio.h"
#include "muse_board.h"
#include "muse_mem.h"
#include "muse_press_order.h"
#include "muse_pmu.h"

static const char *TAG = "board";

#define LCD_W 320
#define LCD_H 480
#define LCD_HOST SPI2_HOST
#define LCD_CS GPIO_NUM_12
#define LCD_SCLK GPIO_NUM_5
#define LCD_D0 GPIO_NUM_1
#define LCD_D1 GPIO_NUM_2
#define LCD_D2 GPIO_NUM_3
#define LCD_D3 GPIO_NUM_4
#define LCD_BL GPIO_NUM_6     /* active high */
#define CHUNK_ROWS 20
#define CHUNK_BYTES (LCD_W * CHUNK_ROWS * 2)

#define I2C_SDA GPIO_NUM_8    /* AXP2101, TCA9554, ES8311, touch */
#define I2C_SCL GPIO_NUM_7
#define PMIC_ADDR 0x34
#define EXP_ADDR 0x20         /* TCA9554: P1 panel reset */
#define EXP_REG_OUT 0x01
#define EXP_REG_CFG 0x03
#define EXP_LCD_RST (1 << 1)
#define TP_ADDR 0x3B

#define I2S_MCLK GPIO_NUM_44
#define I2S_BCLK GPIO_NUM_13
#define I2S_DIN GPIO_NUM_14   /* mic */
#define I2S_DOUT GPIO_NUM_16  /* speaker */
#define I2S_WS GPIO_NUM_15

#define TALK_GPIO GPIO_NUM_0  /* BOOT */

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_pmic;
static bool s_pmu;
static i2c_master_dev_handle_t s_exp;
static i2c_master_dev_handle_t s_tp;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static lv_display_t *s_disp;
static lv_indev_t *s_indev;
static uint8_t *s_fb;
static uint8_t *s_chunk[2];
static SemaphoreHandle_t s_chunk_free;
static SemaphoreHandle_t s_lv_lock;
static SemaphoreHandle_t s_started;
static esp_err_t s_start_err;
static muse_gpio_button_t s_talk;

/*
 * The vendor's table ends without DISPON (0x29): its bsp_display.c turns the
 * panel on afterwards with esp_lcd_panel_disp_on_off(panel, false), since
 * esp_lcd_axs15231b's disp_on_off (2.1.1: panel_axs15231b_disp_off) sends
 * DISPOFF for true and DISPON for false. The table sends DISPON itself
 * instead, after sleep-out as the Guition JC3248W535's and the S3 LCD-3.49's
 * tables do, so nothing here calls disp_on_off.
 */
static const axs15231b_lcd_init_cmd_t s_lcd_init[] = {
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0xA5}, 8, 0},
    {0xA0, (uint8_t[]){0xC0, 0x10, 0x00, 0x02, 0x00, 0x00, 0x04, 0x3F, 0x20, 0x05, 0x3F, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x00}, 17, 0},
    {0xA2, (uint8_t[]){0x30, 0x3C, 0x24, 0x14, 0xD0, 0x20, 0xFF, 0xE0, 0x40, 0x19, 0x80, 0x80, 0x80, 0x20, 0xf9, 0x10, 0x02, 0xff, 0xff, 0xF0, 0x90, 0x01, 0x32, 0xA0, 0x91, 0xE0, 0x20, 0x7F, 0xFF, 0x00, 0x5A}, 31, 0},
    {0xD0, (uint8_t[]){0xE0, 0x40, 0x51, 0x24, 0x08, 0x05, 0x10, 0x01, 0x20, 0x15, 0x42, 0xC2, 0x22, 0x22, 0xAA, 0x03, 0x10, 0x12, 0x60, 0x14, 0x1E, 0x51, 0x15, 0x00, 0x8A, 0x20, 0x00, 0x03, 0x3A, 0x12}, 30, 0},
    {0xA3, (uint8_t[]){0xA0, 0x06, 0xAa, 0x00, 0x08, 0x02, 0x0A, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x55, 0x55}, 22, 0},
    {0xC1, (uint8_t[]){0x31, 0x04, 0x02, 0x02, 0x71, 0x05, 0x24, 0x55, 0x02, 0x00, 0x41, 0x00, 0x53, 0xFF, 0xFF, 0xFF, 0x4F, 0x52, 0x00, 0x4F, 0x52, 0x00, 0x45, 0x3B, 0x0B, 0x02, 0x0d, 0x00, 0xFF, 0x40}, 30, 0},
    {0xC3, (uint8_t[]){0x00, 0x00, 0x00, 0x50, 0x03, 0x00, 0x00, 0x00, 0x01, 0x80, 0x01}, 11, 0},
    {0xC4, (uint8_t[]){0x00, 0x24, 0x33, 0x80, 0x00, 0xea, 0x64, 0x32, 0xC8, 0x64, 0xC8, 0x32, 0x90, 0x90, 0x11, 0x06, 0xDC, 0xFA, 0x00, 0x00, 0x80, 0xFE, 0x10, 0x10, 0x00, 0x0A, 0x0A, 0x44, 0x50}, 29, 0},
    {0xC5, (uint8_t[]){0x18, 0x00, 0x00, 0x03, 0xFE, 0x3A, 0x4A, 0x20, 0x30, 0x10, 0x88, 0xDE, 0x0D, 0x08, 0x0F, 0x0F, 0x01, 0x3A, 0x4A, 0x20, 0x10, 0x10, 0x00}, 23, 0},
    {0xC6, (uint8_t[]){0x05, 0x0A, 0x05, 0x0A, 0x00, 0xE0, 0x2E, 0x0B, 0x12, 0x22, 0x12, 0x22, 0x01, 0x03, 0x00, 0x3F, 0x6A, 0x18, 0xC8, 0x22}, 20, 0},
    {0xC7, (uint8_t[]){0x50, 0x32, 0x28, 0x00, 0xa2, 0x80, 0x8f, 0x00, 0x80, 0xff, 0x07, 0x11, 0x9c, 0x67, 0xff, 0x24, 0x0c, 0x0d, 0x0e, 0x0f}, 20, 0},
    {0xC9, (uint8_t[]){0x33, 0x44, 0x44, 0x01}, 4, 0},
    {0xCF, (uint8_t[]){0x2C, 0x1E, 0x88, 0x58, 0x13, 0x18, 0x56, 0x18, 0x1E, 0x68, 0x88, 0x00, 0x65, 0x09, 0x22, 0xC4, 0x0C, 0x77, 0x22, 0x44, 0xAA, 0x55, 0x08, 0x08, 0x12, 0xA0, 0x08}, 27, 0},
    {0xD5, (uint8_t[]){0x40, 0x8E, 0x8D, 0x01, 0x35, 0x04, 0x92, 0x74, 0x04, 0x92, 0x74, 0x04, 0x08, 0x6A, 0x04, 0x46, 0x03, 0x03, 0x03, 0x03, 0x82, 0x01, 0x03, 0x00, 0xE0, 0x51, 0xA1, 0x00, 0x00, 0x00}, 30, 0},
    {0xD6, (uint8_t[]){0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x93, 0x00, 0x01, 0x83, 0x07, 0x07, 0x00, 0x07, 0x07, 0x00, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x00, 0x84, 0x00, 0x20, 0x01, 0x00}, 30, 0},
    {0xD7, (uint8_t[]){0x03, 0x01, 0x0b, 0x09, 0x0f, 0x0d, 0x1E, 0x1F, 0x18, 0x1d, 0x1f, 0x19, 0x40, 0x8E, 0x04, 0x00, 0x20, 0xA0, 0x1F}, 19, 0},
    {0xD8, (uint8_t[]){0x02, 0x00, 0x0a, 0x08, 0x0e, 0x0c, 0x1E, 0x1F, 0x18, 0x1d, 0x1f, 0x19}, 12, 0},
    {0xD9, (uint8_t[]){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDD, (uint8_t[]){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDF, (uint8_t[]){0x44, 0x73, 0x4B, 0x69, 0x00, 0x0A, 0x02, 0x90}, 8, 0},
    {0xE0, (uint8_t[]){0x3B, 0x28, 0x10, 0x16, 0x0c, 0x06, 0x11, 0x28, 0x5c, 0x21, 0x0D, 0x35, 0x13, 0x2C, 0x33, 0x28, 0x0D}, 17, 0},
    {0xE1, (uint8_t[]){0x37, 0x28, 0x10, 0x16, 0x0b, 0x06, 0x11, 0x28, 0x5C, 0x21, 0x0D, 0x35, 0x14, 0x2C, 0x33, 0x28, 0x0F}, 17, 0},
    {0xE2, (uint8_t[]){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE3, (uint8_t[]){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x32, 0x2F, 0x0F}, 17, 0},
    {0xE4, (uint8_t[]){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE5, (uint8_t[]){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0F}, 17, 0},
    {0xA4, (uint8_t[]){0x85, 0x85, 0x95, 0x82, 0xAF, 0xAA, 0xAA, 0x80, 0x10, 0x30, 0x40, 0x40, 0x20, 0xFF, 0x60, 0x30}, 16, 0},
    {0xA4, (uint8_t[]){0x85, 0x85, 0x95, 0x85}, 4, 0},
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 8, 0},
    {0x13, (uint8_t[]){0x00}, 0, 0},
    {0x11, (uint8_t[]){0x00}, 0, 120},
    {0x29, (uint8_t[]){0x00}, 0, 100},
    {0x2C, (uint8_t[]){0x00, 0x00, 0x00, 0x00}, 4, 0},
};

/* A bare command over QSPI, framed as the component's tx_param frames it
 * (write opcode 0x02, the command in bits 8-15). */
static esp_err_t lcd_cmd(uint8_t cmd)
{
    return esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (cmd << 8), NULL, 0);
}

static esp_err_t reg_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(dev, buf, sizeof(buf), 100);
}

static esp_err_t reg_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(dev, &reg, 1, val, 1, 100);
}

/* xiaozhi-esp32's Pmic constructor: DC1 at 3.3 V, ALDO1/BLDO1/BLDO2 on for the
 * codec and panel, charger tuned for a small Li-Po. muse_pmu_init() then sets
 * the 10 s PWR hold-off the other AXP2101 boards use. main/led_status.c powers
 * the status-screen build with the same sequence. */
static esp_err_t pmic_init(void)
{
    static const uint8_t seq[][2] = {
        {0x22, 0b110},
        {0x27, 0x10},
        {0x80, 0x01},                       /* disable all DC/DCs but DC1 */
        {0x90, 0x00},
        {0x91, 0x00},                       /* all LDOs off */
        {0x82, (3300 - 1500) / 100},        /* DC1 -> 3.3 V */
        {0x92, (3300 - 500) / 100},         /* ALDO1 -> 3.3 V */
        {0x96, (1500 - 500) / 100},
        {0x97, (2800 - 500) / 100},
        {0x90, 0x31},                       /* ALDO1, BLDO1, BLDO2 on */
        {0x64, 0x02},                       /* charger CV 4.1 V */
        {0x61, 0x02},                       /* precharge 50 mA */
        {0x62, 0x08},                       /* charge 200 mA */
        {0x63, 0x01},                       /* terminate at 25 mA */
    };
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        ESP_RETURN_ON_ERROR(reg_write(s_pmic, seq[i][0], seq[i][1]), TAG, "pmic reg 0x%02x", seq[i][0]);
    }
    return ESP_OK;
}

/* Vendor io_expander_init: P1 output, low 100 ms, high, settle 200 ms. */
static esp_err_t expander_init(void)
{
    uint8_t cfg = 0xff;
    ESP_RETURN_ON_ERROR(reg_read(s_exp, EXP_REG_CFG, &cfg), TAG, "expander cfg");
    ESP_RETURN_ON_ERROR(reg_write(s_exp, EXP_REG_CFG, cfg & ~EXP_LCD_RST), TAG, "expander dir");
    ESP_RETURN_ON_ERROR(reg_write(s_exp, EXP_REG_OUT, 0x00), TAG, "expander rst low");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(reg_write(s_exp, EXP_REG_OUT, EXP_LCD_RST), TAG, "expander rst high");
    vTaskDelay(pdMS_TO_TICKS(200));
    return ESP_OK;
}

static esp_err_t init(void)
{
    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &s_i2c), TAG, "i2c");
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .scl_speed_hz = 400000,
    };
    i2c_device_config_t c = dev_cfg;
    c.device_address = PMIC_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &c, &s_pmic), TAG, "pmic i2c");
    c.device_address = EXP_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &c, &s_exp), TAG, "expander i2c");
    c.device_address = TP_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &c, &s_tp), TAG, "touch i2c");

    ESP_RETURN_ON_ERROR(pmic_init(), TAG, "pmic");
    ESP_RETURN_ON_ERROR(expander_init(), TAG, "expander");

    i2c_master_bus_rm_device(s_pmic);
    s_pmic = NULL;
    esp_err_t err = muse_pmu_init(s_i2c, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PMU unavailable (%s): no battery status", esp_err_to_name(err));
    }
    s_pmu = err == ESP_OK;
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_talk, TALK_GPIO), TAG, "talk button");
    s_talk.pressed = gpio_get_level(TALK_GPIO) == 0;
    return ESP_OK;
}

static bool IRAM_ATTR on_chunk_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *ctx)
{
    (void)io;
    (void)edata;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_chunk_free, &woken);
    return woken == pdTRUE;
}

/*
 * Direct mode: LVGL redraws only what changed, in place in s_fb, and calls
 * this once per area. After the last one the whole frame goes out from row 0,
 * since the panel can't be sent a window lower down. Each piece is copied
 * into internal RAM while the one before is on the wire (the SPI DMA can't
 * keep up reading PSRAM while both cores draw).
 */
static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    (void)area;
    (void)px;
    if (lv_display_flush_is_last(disp)) {
        int k = 0;
        for (int y = 0; y < LCD_H; y += CHUNK_ROWS) {
            xSemaphoreTake(s_chunk_free, portMAX_DELAY);
            memcpy(s_chunk[k], s_fb + (size_t)y * LCD_W * 2, CHUNK_BYTES);
            if (esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_W, y + CHUNK_ROWS, s_chunk[k]) != ESP_OK) {
                xSemaphoreGive(s_chunk_free);
                muse_display_fault();   /* that piece isn't on the panel */
            }
            k ^= 1;
        }
        /* Both pieces back: the frame is on the panel and s_fb is LVGL's again. */
        xSemaphoreTake(s_chunk_free, portMAX_DELAY);
        xSemaphoreTake(s_chunk_free, portMAX_DELAY);
        xSemaphoreGive(s_chunk_free);
        xSemaphoreGive(s_chunk_free);
    }
    lv_display_flush_ready(disp);
}

#define TOUCH_GAP_US 80000   /* past the reports' gap with nothing new, the finger is up */

/*
 * The AXS15231B's touch answers this 11-byte read command with 8 bytes, the
 * record esp_lcd_axs15231b 2.1.1 reads (touch_axs15231b_read_data): the
 * gesture, the point count, then X and Y in 12 bits each, X's top two bits
 * the event (1: lifted). As on the S3 LCD-3.49's AXS15231B, the controller
 * reports while a finger is on the glass and answers 0xD3 in every byte when
 * it has nothing new, so the last report stands until the reports' gap has
 * passed with nothing new: then the finger is up. A record with no point, or
 * a lifted one, is the lift. A gesture frame with a finger has the finger
 * still on the glass but no point of it: a held press stays at its last
 * point, and it is no lift, nor is nothing new after it until a record with
 * a point (or none) comes, after a press that ended as lost too: a held press
 * ends as lost (no click) once the reports' gap has passed with nothing new. A read that fails, or a frame with an impossible point count (a
 * corrupt frame), is no lift: a held press stays (no click on what it holds)
 * until the reports' gap has passed since its last report, then ends as lost,
 * and nothing new is no lift until it has lasted the gap since the failure.
 */
static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    static const uint8_t cmd[11] = { 0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08 };
    static bool down, gone;   /* gone: a press ended as lost, its finger not yet read up */
    static lv_point_t point;
    static int64_t last_us;
    /* A read failed since the last report (it may have missed one), and the first read that worked after it. Before
     * the first report, as after a failed read: the controller reports a finger only every so often, so nothing new
     * is no lift until a gap of it. */
    static bool missed = true;
    static int64_t ok_since;
    static bool unsure;   /* a gesture frame since the last record with a point (or none): nothing new is no lift */
    uint8_t buf[8];
    bool ok = i2c_master_transmit(s_tp, cmd, sizeof(cmd), 20) == ESP_OK &&
              i2c_master_receive(s_tp, buf, sizeof(buf), 20) == ESP_OK;
    bool fresh = false;
    for (size_t i = 0; ok && i < sizeof(buf); i++) {
        fresh = fresh || buf[i] != 0xD3;
    }
    if (fresh && buf[1] >= 5) {
        ok = fresh = false;   /* an impossible point count: a corrupt frame, a read that failed */
    }
    int64_t now = esp_timer_get_time();
    if (!ok) {
        missed = true;
        ok_since = 0;
    } else if (missed && !ok_since) {
        ok_since = now;
    }
    if (fresh) {
        missed = false;
        bool finger = buf[1] > 0 && (buf[2] >> 6) != 1;
        /* A gesture frame: a finger, but no point of it to read, the lost press's finger too: nothing new after it
         * is no lift until a record with its point, or with none. */
        unsure = finger && buf[0] != 0;
        if (finger && (gone || unsure)) {
            muse_input_touch_unread();   /* the lost press's finger, or a gesture frame: neither a lift nor a touch */
        } else {
            down = finger;
            gone = false;
            if (down) {
                int x = (buf[2] & 0x0F) << 8 | buf[3];
                int y = (buf[4] & 0x0F) << 8 | buf[5];
                point.x = x < LCD_W ? x : LCD_W - 1;
                point.y = y < LCD_H ? y : LCD_H - 1;
            }
        }
        last_us = now;
    } else if (unsure || (missed && !(ok && now - ok_since > TOUCH_GAP_US))) {
        /* Not read, nothing new only since a read that failed, or since a gesture frame: no lift yet. A press it
         * can't read any more still ends past the reports' gap, as lost (no click). */
        muse_input_touch_unread();
        if (down && now - last_us > TOUCH_GAP_US) {
            if (lv_indev_active() == indev) lv_indev_wait_release(indev);
            down = false;
            gone = true;
        }
    } else if (now - last_us > TOUCH_GAP_US) {
        missed = false;   /* nothing new on reads that worked for the whole gap */
        down = gone = false;
    } else if (gone) {
        muse_input_touch_unread();   /* nothing new since the lost press's finger was read: no lift yet */
    }
    data->point = point;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Runs on the LVGL task, so the panel's SPI interrupt lands on its core. */
static esp_err_t lcd_start(void)
{
    const ledc_timer_config_t bl_timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t bl_ch = {
        .gpio_num = LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&bl_timer), TAG, "backlight timer");
    ESP_RETURN_ON_ERROR(ledc_channel_config(&bl_ch), TAG, "backlight");

    s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_chunk[0] = heap_caps_malloc(CHUNK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_chunk[1] = heap_caps_malloc(CHUNK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_chunk_free = xSemaphoreCreateCounting(2, 2);
    ESP_RETURN_ON_FALSE(s_fb && s_chunk[0] && s_chunk[1] && s_chunk_free, ESP_ERR_NO_MEM, TAG, "frame buffers");
    memset(s_fb, 0, LCD_W * LCD_H * 2);

    const spi_bus_config_t bus = AXS15231B_PANEL_BUS_QSPI_CONFIG(LCD_SCLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3, CHUNK_BYTES);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "lcd bus");
    esp_lcd_panel_io_spi_config_t io_cfg = AXS15231B_PANEL_IO_QSPI_CONFIG(LCD_CS, on_chunk_sent, NULL);
    io_cfg.pclk_hz = 40 * 1000 * 1000;   /* vendor EXAMPLE_LCD_PIXEL_CLOCK_HZ */
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io), TAG, "lcd io");
    axs15231b_vendor_config_t vendor_cfg = {
        .init_cmds = s_lcd_init,
        .init_cmds_size = sizeof(s_lcd_init) / sizeof(s_lcd_init[0]),
        .flags.use_qspi_interface = 1,
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = GPIO_NUM_NC,   /* reset came from the expander */
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_cfg,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_axs15231b(s_io, &panel_cfg, &s_panel), TAG, "lcd panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "lcd reset");
    /* Ends in DISPON (s_lcd_init): no esp_lcd_panel_disp_on_off(), whose true sends DISPOFF. */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "lcd init");

    lv_init();
    lv_tick_set_cb(tick_ms);
    s_disp = lv_display_create(LCD_W, LCD_H);
    ESP_RETURN_ON_FALSE(s_disp, ESP_ERR_NO_MEM, TAG, "lv display");
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    lv_display_set_buffers(s_disp, s_fb, NULL, LCD_W * LCD_H * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(s_disp, flush);

    if (i2c_master_probe(s_i2c, TP_ADDR, 50) == ESP_OK) {
        s_indev = lv_indev_create();
        lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(s_indev, touch_read);
        lv_indev_set_display(s_indev, s_disp);
    } else {
        ESP_LOGW(TAG, "touch controller not answering at 0x%02x", TP_ADDR);
    }
    return ESP_OK;
}

static void lvgl_task(void *arg)
{
    (void)arg;
    s_start_err = lcd_start();
    xSemaphoreGive(s_started);
    if (s_start_err != ESP_OK) {
        vTaskDelete(NULL);
    }
    for (;;) {
        xSemaphoreTakeRecursive(s_lv_lock, portMAX_DELAY);
        uint32_t ms = lv_timer_handler();
        xSemaphoreGiveRecursive(s_lv_lock);
        ms = ms < 5 ? 5 : ms > 50 ? 50 : ms;
        vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
    }
}

static lv_display_t *display_start(lv_indev_t **touch)
{
    s_lv_lock = xSemaphoreCreateRecursiveMutex();
    s_started = xSemaphoreCreateBinary();
    if (!s_lv_lock || !s_started ||
        xTaskCreatePinnedToCoreWithCaps(lvgl_task, "lvgl", 8192, NULL, MUSE_UI_PRIORITY, NULL, MUSE_UI_CORE,
                                        MUSE_BIG_CAPS) != pdPASS) {
        return NULL;
    }
    xSemaphoreTake(s_started, portMAX_DELAY);
    if (s_start_err != ESP_OK) {
        return NULL;
    }
    *touch = s_indev;
    return s_disp;
}

static bool display_lock(int timeout_ms)
{
    return xSemaphoreTakeRecursive(s_lv_lock, timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void display_unlock(void)
{
    xSemaphoreGiveRecursive(s_lv_lock);
}

static void set_brightness(int pct)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, pct * 1023 / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

/* One ES8311 does both directions over a duplex I2S bus, MCLK from its pin. */
static esp_err_t audio_init(esp_codec_dev_handle_t *spk, esp_codec_dev_handle_t *mic)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s channel");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &std_cfg), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s tx on");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(rx), TAG, "i2s rx on");

    audio_codec_i2s_cfg_t i2s_cfg = { .port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t i2c_cfg = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(data_if && ctrl_if && gpio_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");

    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = GPIO_NUM_NC,              /* no amp GPIO; the speaker is always enabled */
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },
    };
    const audio_codec_if_t *codec = es8311_codec_new(&es_cfg);
    ESP_RETURN_ON_FALSE(codec, ESP_FAIL, TAG, "ES8311 not responding");

    esp_codec_dev_cfg_t out_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data_if };
    esp_codec_dev_cfg_t in_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = codec, .data_if = data_if };
    *spk = esp_codec_dev_new(&out_cfg);
    *mic = esp_codec_dev_new(&in_cfg);
    return *spk && *mic ? ESP_OK : ESP_FAIL;
}

static unsigned poll_buttons(void)
{
    return muse_gpio_button_poll(&s_talk);
}

static esp_err_t read_power(muse_power_t *out)
{
    return s_pmu ? muse_pmu_read_power(out) : ESP_ERR_INVALID_STATE;
}

/*
 * No power switch or latch: the chip deep-sleeps until BOOT is pressed, which
 * restarts it (init pulses the panel's reset again). The AXP2101 keeps the
 * panel's rails up meanwhile, so the panel gets DISPOFF and SLPIN rather than
 * driving its last frame behind the dark backlight: sent as bare commands,
 * since disp_on_off(false) sends DISPON (s_lcd_init) and the component has no
 * disp_sleep. Under LVGL's lock, kept, so neither lands between a frame's
 * pieces and nothing is drawn after them; past a stuck lock it sleeps anyway.
 */
static esp_err_t power_off(void)
{
    set_brightness(0);
    while (gpio_get_level(TALK_GPIO) == 0) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_RETURN_ON_ERROR(esp_sleep_enable_ext0_wakeup(TALK_GPIO, 0), TAG, "wake button");
    if (s_io && display_lock(500)) {
        lcd_cmd(0x28);   /* DISPOFF */
        lcd_cmd(0x10);   /* SLPIN */
    }
    esp_deep_sleep_start();
    return ESP_FAIL;
}

static void safe_display_off(void)
{
    muse_board_pin_hold(LCD_BL, 0);
}

static bool safe_key(void)
{
    return muse_gpio_safe_key(TALK_GPIO, true);
}

static const muse_board_t s_board = {
    .name = "Waveshare ESP32-S3-Touch-LCD-3.5B-C",
    .width = LCD_W,
    .height = LCD_H,
    .round = false,
    .touch = true,
    .diagonal_in = 3.5f,
    .talk_button = "boot",
    .aux_button = "boot",
    .talk_hint = { LV_ALIGN_BOTTOM_RIGHT, -16, -8 },
    .touch_talk = true,
    .frame_ms = 40,
    .init = init,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = display_unlock,
    .set_brightness = set_brightness,
    /* No panel_sleep: the screen goes dark with the backlight only, as on the
     * Guition JC3248W535 and the S3 LCD-3.49. A touch wakes it, and on the
     * S3 LCD-3.49's AXS15231B DISPOFF stops the touch scan. */
    .safe_display_off = safe_display_off,
    .audio_init = audio_init,
    .mic_slot = 0,
    .poll_buttons = poll_buttons,
    .read_power = read_power,
    .power_off = power_off,
    .safe_key = safe_key,
};

const muse_board_t *muse_board_get(void)
{
    return &s_board;
}
