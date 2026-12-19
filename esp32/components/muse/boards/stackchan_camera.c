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
 * The M5Stack Stack-Chan's camera: the CoreS3's GC0308 (0.3 MP) on 8-bit DVP,
 * through the BSP (espressif/m5stack_core_s3: its pins, its camera supply and its camera line on the AW9523,
 * BSP_CAMERA_EN) and esp_video and esp_cam_sensor (2.0.1 each, pinned in main/idf_component.yml: what this relies
 * on of them, their start and stream, and the GC0308's table, is theirs at that version). The driver's mode sends 640x480
 * YUYV; the ESP32-S3 has no JPEG encoder, so Espressif's
 * esp_new_jpeg encodes the frame in software, straight from YUYV, at the first
 * of QUALITIES that fits STACKCHAN_CAMERA_JPEG_MAX. A 320x240 photo is the
 * frame halved each way (each pixel the mean of four), which also makes the
 * on-screen copy: the panel is 320x240.
 *
 * The DVP controller is ESP-IDF's (CONFIG_CAM_CTRL_DVP_ENABLE off in the
 * overlay): it DMAs each frame straight into esp_video's PSRAM buffers, with
 * no internal receive buffer and no copy task to fall behind and tear it.
 * esp_video's frame buffers and the DVP controller exist, and the sensor is out
 * of reset, only while a capture runs; esp_video itself stays started from the
 * first capture (video_start()). Between captures BSP_CAMERA_EN holds the
 * sensor in reset, as at boot (the BSP's expander starts with every output
 * low). The BSP's own "off" (bsp_feature_enable(BSP_FEATURE_CAMERA, false))
 * isn't used: it leaves the camera's LDOs enabled and sets ALDO3 to 0.5 V,
 * under a sensor whose SCCB pins sit on the bus the touch panel, the AXP2101
 * and both expanders share. So the LDOs stay on from the first capture.
 */
#include "stackchan_camera.h"
#include "sdkconfig.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_cache.h"
#include "esp_check.h"
#if !CONFIG_CAM_CTRL_DVP_ENABLE
#include "esp_cam_ctlr_dvp.h"   /* ESP-IDF's DVP controller: its creation is wrapped below */
#endif
#include "esp_heap_caps.h"
#include "esp_jpeg_enc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "linux/videodev2.h"
#include "muse_board.h"
#if CONFIG_MUSE_GADGET_BLE_LIVE_CALL
#include "muse_call.h"
#endif
#include "muse_input.h"
#include "muse_lvgl_hold.h"
#include "muse_pmu.h"
#include "muse_ui.h"
#include "muse_voice.h"

/* devices/sdkconfig.muse-m5stack-stackchan sets these with the option. */
#if !CONFIG_CAMERA_GC0308 || !CONFIG_CAMERA_GC0308_DVP_DEFAULT_FMT_YUV422_YUYV_640X480_16FPS
#error "CONFIG_MUSE_STACKCHAN_CAMERA needs the GC0308 driver with 640x480 YUYV as its default format"
#endif

#define BUFFERS        2
#define SETTLE_US      1500000  /* auto exposure and white balance catch up, from the stream's start; and the head's
                                   last move ends, from the hold's acknowledgement */
#define FRAME_WAIT_S   2        /* a stream that stops sending frames */
#define GRAB_LIMIT_US  (SETTLE_US + 3000000)   /* one that sends only broken ones */
#define RESET_TRIES    3        /* the AW9523's write, on a bus the board's other devices share */
#define NOTICE_MS      150      /* the notice's head start on a lit screen, before the sensor powers up */
#define LIT_WAIT_MS    1500     /* for a dark screen to light: no photo without the notice in view */
/* The BSP's camera supply (bsp_feature_enable(BSP_FEATURE_CAMERA, true)): ALDO3 at 3.3 V, with BLDO1 and BLDO2. */
#define CAM_LDO_VREG   0x94
#define CAM_LDO_3V3    ((3300 - 500) / 100)
#define CAM_LDO_BITS   0x34
#define FRAME_BYTES(w, h) ((size_t)(w) * (h) * 2)   /* YUYV */
/* The encoder's output buffer has room past the cap, so a JPEG that fits it is never one cut short. */
#define JPEG_ROOM(w, h) (FRAME_BYTES(w, h) + 4096)
#define PSRAM          (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define GC0308_ADDR    0x21     /* its SCCB address, on the BSP's bus */
#define AW9523_ADDR    0x58     /* the CoreS3's IO expander (BSP_IO_EXPANDER_ADDRESS) */
#define AW9523_OUT_P1  0x03     /* its P1 output latch: BSP_CAMERA_EN is P1_0 */
#define SCCB_MS        100

/* Highest first, as the other boards' (p4_csi_camera.c, mosaico_camera.c), 5 apart all the way down, so the one
 * kept is within 5 of the best that fits. */
static const int QUALITIES[] = { 100, 95, 90, 85, 80, 75, 70, 65, 60, 55, 50, 45, 40, 35, 30, 25, 20 };

static const char *TAG = "stackchan.camera";

typedef struct {
    uint8_t *jpeg;
    uint8_t *half;   /* the frame at 320x240, YUYV: the on-screen copy */
    int quality;
} shot_t;

static int s_fd = -1;
static uint8_t *s_buf[BUFFERS];
static size_t s_buf_len[BUFFERS];
static int s_want_w = STACKCHAN_CAMERA_W, s_want_h = STACKCHAN_CAMERA_H;
/* esp_video's first start failed, a stream would not stop, or the sensor wasn't put back into reset: the camera
 * stays off until a restart. */
static bool s_stuck;
/* stackchan_camera_off(): the board is powering off and has stopped the screen; no photo until a restart. */
static atomic_bool s_off;
/* stackchan_camera_epoch(), and the one the take under way runs for. */
static atomic_uint s_epoch;
static uint32_t s_take_epoch;

/* ---- Pixels (plain C, tested on the host) ---- */

/* w x h YUYV to (w / 2) x (h / 2) YUYV: each output pixel the mean of the four it covers, each pair's chroma the
 * mean of the eight. w a multiple of 4, h even. */
static void stackchan_camera_halve(const uint8_t *in, int w, int h, uint8_t *out)
{
    size_t stride = (size_t)w * 2;
    for (int y = 0; y < h / 2; y++) {
        const uint8_t *a = in + (size_t)(2 * y) * stride, *b = a + stride;
        uint8_t *o = out + (size_t)y * (stride / 2);
        for (int x = 0; x < w / 4; x++, a += 8, b += 8, o += 4) {
            o[0] = (uint8_t)((a[0] + a[2] + b[0] + b[2] + 2) >> 2);
            o[1] = (uint8_t)((a[1] + a[5] + b[1] + b[5] + 2) >> 2);
            o[2] = (uint8_t)((a[4] + a[6] + b[4] + b[6] + 2) >> 2);
            o[3] = (uint8_t)((a[3] + a[7] + b[3] + b[7] + 2) >> 2);
        }
    }
}

static uint8_t clamp8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* One YUYV pixel as RGB565, high byte first (muse_ui_image_draw's order): full-range BT.601, as a JPEG viewer
 * shows the same bytes. */
static void rgb565_be(int y, int u, int v, uint8_t *out)
{
    u -= 128;
    v -= 128;
    int r = clamp8(y + ((359 * v) >> 8)), g = clamp8(y - ((88 * u + 183 * v) >> 8)), b = clamp8(y + ((454 * u) >> 8));
    uint16_t p = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
    out[0] = (uint8_t)(p >> 8);
    out[1] = (uint8_t)p;
}

/* Rows [row, row + rows) of a w x h picture fitted (nearest pixel, aspect kept) from the iw x ih YUYV one, as
 * RGB565 high byte first: out_w (<= w) pixels a row, the picture's width on the screen. */
static void stackchan_camera_fit_rows(const uint8_t *in, int iw, int ih, int out_w, int out_h, int row, int rows,
                                      uint8_t *out)
{
    for (int y = row; y < row + rows; y++) {
        const uint8_t *src = in + (size_t)(y * ih / out_h) * iw * 2;
        for (int x = 0; x < out_w; x++, out += 2) {
            int sx = x * iw / out_w;
            const uint8_t *m = src + (size_t)(sx & ~1) * 2;   /* its pair: Y0 U Y1 V */
            rgb565_be(m[(sx & 1) * 2], m[1], m[3], out);
        }
    }
}

/* ---- end of the host-tested part ---- */

/* The AW9523 on the BSP's bus, the camera's own handle: added at the first use and kept. */
static i2c_master_dev_handle_t s_aw;
/* A high write went to the reset line, or it read high, since it last read low: until then the line is low as the
 * camera left it (or as the board started it), whatever a failed read says. */
static bool s_line_raised;

static bool in_view(void);

/* The sensor's reset line (BSP_CAMERA_EN, the AW9523's P1_0) to high or low on the chip's own P1 latch: read, only
 * that bit changed, written, read again, RESET_TRIES reads at most. Not through the BSP driver: its copy of the
 * outputs can be stale, and its whole-register write from that copy could close the body's 5 V switch (P0_1)
 * without the board's precharge. P0 is never written. ESP_OK once the latch reads that level; going high, each
 * write only with the notice still in view (ESP_ERR_NOT_ALLOWED once it isn't: the low path is never held back);
 * the handle's own error if it can't be added; ESP_FAIL otherwise. */
static esp_err_t camera_line(bool high)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AW9523_ADDR, .scl_speed_hz = 400000,
    };
    if (!s_aw) {
        esp_err_t err = i2c_master_bus_add_device(bsp_i2c_get_handle(), &cfg, &s_aw);
        if (err != ESP_OK) {
            s_aw = NULL;
            return err;
        }
    }
    uint8_t reg = AW9523_OUT_P1, bit = (uint8_t)(BSP_CAMERA_EN >> 8), latch;
    for (int i = 0; i < RESET_TRIES; i++) {
        if (i2c_master_transmit_receive(s_aw, &reg, 1, &latch, 1, SCCB_MS) == ESP_OK) {
            if (!!(latch & bit) == high) {
                return ESP_OK;
            }
            if (high && !in_view()) {
                return ESP_ERR_NOT_ALLOWED;   /* lost since the last attempt: no high write from here */
            }
            /* A write can land and still report a failure: the next read decides. */
            if (high) s_line_raised = true;
            uint8_t buf[2] = { reg, (uint8_t)(high ? latch | bit : latch & ~bit) };
            (void)i2c_master_transmit(s_aw, buf, sizeof(buf), SCCB_MS);
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return i2c_master_transmit_receive(s_aw, &reg, 1, &latch, 1, SCCB_MS) == ESP_OK && !!(latch & bit) == high
               ? ESP_OK : ESP_FAIL;
}

/* The sensor back into reset, its line low; then the notice goes. Whether the notice was still in view as the line
 * went low, or failed to (a loss during the teardown is the capture's too). One that won't go low keeps the notice
 * up and the camera off until a restart. With no high write since it last read low (none this capture, or no handle
 * to the AW9523 at all), the line is low as it was, however its read goes. */
static bool sensor_reset(void)
{
    if (!s_line_raised || camera_line(false) == ESP_OK) {
        s_line_raised = false;
        bool seen = in_view();
        muse_ui_camera_notice_hide();
        return seen;
    }
    ESP_LOGE(TAG, "the camera's reset line didn't go low: the camera stays off until a restart");
    s_stuck = true;
    return in_view();   /* its notice stays up */
}

/* close() frees the frame buffers, then the sensor goes back into reset; esp_video stays started (video_start()).
 * Whether the notice was in view until then (sensor_reset()). */
static bool close_camera(void)
{
    if (s_fd >= 0) {
        close(s_fd);
        s_fd = -1;
    }
    memset(s_buf, 0, sizeof(s_buf));
    return sensor_reset();
}

/* A capture's failure, logged where it happens, before anything is torn down: with the internal DMA heap (the
 * DVP's DMA descriptors and the controller) and PSRAM's largest block (the frames), so a field report shows which
 * was short. */
static bool s_logged;   /* this capture's failure was logged where it happened */

static void log_failure(const char *at, esp_err_t err)
{
    s_logged = true;
    ESP_LOGW(TAG, "capture failed at %s: %s (internal DMA heap: %u bytes free, %u largest block; PSRAM: %u largest)",
             at, esp_err_to_name(err), (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

/* The notice on the panel since it was shown, not lost to the screen going dark or to video meanwhile
 * (muse_ui_camera_notice_shown latches that until the next capture), LVGL running, the board not powering off and
 * the owner the same (stackchan_camera_revoke). */
static bool in_view(void)
{
    return !atomic_load(&s_off) && atomic_load(&s_epoch) == s_take_epoch && muse_ui_camera_notice_shown()
           && !muse_lvgl_hold_stopped();
}


/* An error from below, for the camera's words: out of memory as it is, anything else a failure (a PMU that isn't
 * there reads as "busy" otherwise, a bus timeout as "no frame"). */
static esp_err_t below(esp_err_t err)
{
    return err == ESP_OK || err == ESP_ERR_NO_MEM ? err : ESP_FAIL;
}

/* esp_video, started once, at the first capture (the sensor out of reset, so it's detected), and kept until a
 * restart: its sensor object, SCCB device, DVP port and video device (small records, not measured), and the LCD_CAM
 * clock. Each open applies the sensor's init table again; the DVP controller, its GDMA channel and its full-frame
 * spare are made at STREAMON and deleted at STREAMOFF. It isn't torn down after a photo because esp_video 2.0.1's
 * deinit ignores an SCCB removal the bus refuses (the device stays, its handle lost) and ESP-IDF 6.0.3's
 * esp_cam_ctlr_dvp_deinit() takes the LCD_CAM clock's reference again where it should release it; both are theirs to
 * fix. esp_video 2.0.1 also can't undo a start that fails part-way (the DVP port up, its SCCB device or video device
 * not made), so a first start that fails keeps the camera off until a restart. A sensor it didn't find stays not
 * found until then: each capture shows the notice, raises the line and finds no device, without a latch. */
static bool s_video_started;

static esp_err_t video_start(void)
{
    const esp_video_init_dvp_config_t dvp = {
        .sccb_config = { .init_sccb = false, .i2c_handle = bsp_i2c_get_handle(), .freq = 100000 },
        .reset_pin = BSP_CAMERA_RST,
        .pwdn_pin = -1,
        .dvp_pin = {
            .data_width = 8,
            .data_io = { BSP_CAMERA_D0, BSP_CAMERA_D1, BSP_CAMERA_D2, BSP_CAMERA_D3, BSP_CAMERA_D4, BSP_CAMERA_D5,
                         BSP_CAMERA_D6, BSP_CAMERA_D7 },
            .vsync_io = BSP_CAMERA_VSYNC,
            .de_io = BSP_CAMERA_HSYNC,
            .pclk_io = BSP_CAMERA_PCLK,
            .xclk_io = BSP_CAMERA_GPIO_XCLK,
        },
        .xclk_freq = BSP_CAMERA_XCLK_CLOCK_MHZ * 1000000,
    };
    const esp_video_init_config_t cfg = { .dvp = &dvp };
    esp_err_t err = esp_video_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_video init: %s: the camera stays off until a restart", esp_err_to_name(err));
        s_stuck = true;
        return below(err);
    }
    s_video_started = true;
    return ESP_OK;
}

/* bsp_camera_start()'s steps, each error returned rather than aborted on (the BSP's BSP_ERROR_CHECK), the supply
 * first: the camera's LDOs on as the BSP's camera feature sets them (a no-op once they are), the sensor out of reset
 * (on the chip's latch, see camera_line()), then, at the first capture, esp_video on the shared bus with the BSP's
 * pins. */
static esp_err_t power_up(void)
{
    if (!in_view()) {
        return ESP_ERR_NOT_ALLOWED;   /* lost (or the owner changed) in the notice's head start: no supply either */
    }
    esp_io_expander_handle_t io = bsp_io_expander_init();
    esp_err_t err = below(muse_pmu_ldo_on(CAM_LDO_VREG, CAM_LDO_3V3, CAM_LDO_BITS));
    if (err == ESP_OK) err = io ? below(esp_io_expander_set_dir(io, BSP_CAMERA_EN, IO_EXPANDER_OUTPUT)) : ESP_FAIL;
    if (err == ESP_OK && !in_view()) err = ESP_ERR_NOT_ALLOWED;   /* the screen went dark since the notice */
    if (err == ESP_OK) {
        err = camera_line(true);
        if (err == ESP_OK) s_line_raised = true;   /* it reads high, however it got there: the teardown owes a low */
        if (err != ESP_ERR_NOT_ALLOWED) err = below(err);
    }
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(100));
    err = s_video_started ? ESP_OK : video_start();
    if (err == ESP_OK && !in_view()) err = ESP_ERR_NOT_ALLOWED;   /* lost while it woke */
    return err;
}

/* The sensor at half its pixel clock. At the init table's PCLK = MCLK (20 MHz) each 640x480 YUYV line comes in at
 * 20 MB/s, and the DMA into PSRAM, which code (XIP) and Wi-Fi share, lost bytes from most frames while the robot was
 * busy (Espressif's esp32-camera README warns that YUV or RGB into PSRAM may miss data with Wi-Fi on). Page 0's
 * CLK_DIV_MODE (0x28) = 0x11 divides MCLK by 2 ([6:4] + 1, one high clock [2:0]): 10 MB/s a line, about 7.8 fps. A
 * row then takes twice as long, so the anti-flicker step and the exposure levels, counted in rows, are halved to
 * keep the exposure times of full speed: the step 125 -> 63 rows (10 ms: 50 Hz, as the table), the four levels
 * 625 -> 315 (5 steps). The table's minimum exposure (0xed, 4 rows) stays, so the shortest exposure, in very bright
 * light, is twice as long. The soft reset that starts the init table at each open (0xfe bit 7), and the reset line
 * between captures, put 0x28 back to its default 0x00, and the table writes the exposure steps again: so these go
 * after open() and before STREAMON, with AEC off while its steps change, as the table does, and each value read back
 * (the AEC switch by its bit): a capture whose sensor didn't take them fails rather than stream at full rate. */
static const uint8_t HALF_CLOCK[][3] = {   /* register, value, the bits read back */
    { 0xfe, 0x00, 0x00 },                                             /* page 0 */
    { 0xd2, 0x10, 0x80 },                                             /* AEC off (its enable, bit 7) */
    { 0x28, 0x11, 0xff },                                             /* CLK_DIV_MODE: MCLK / 2 */
    { 0xe2, 0x00, 0xff }, { 0xe3, 0x3f, 0xff },                       /* the anti-flicker step: 63 rows */
    { 0xe4, 0x01, 0xff }, { 0xe5, 0x3b, 0xff }, { 0xe6, 0x01, 0xff }, /* exposure levels 1-4: 315 rows */
    { 0xe7, 0x3b, 0xff }, { 0xe8, 0x01, 0xff }, { 0xe9, 0x3b, 0xff },
    { 0xea, 0x01, 0xff }, { 0xeb, 0x3b, 0xff },
    { 0xd2, 0x90, 0x80 },                                             /* AEC on, as the table leaves it */
};

/* The sensor's SCCB beside esp_video's own, added at the first capture and kept: a removal can find the bus busy
 * with another of its devices, and would lose the handle. */
static i2c_master_dev_handle_t s_sccb;

static esp_err_t half_clock(void)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = GC0308_ADDR, .scl_speed_hz = 100000,
    };
    esp_err_t err = s_sccb ? ESP_OK : i2c_master_bus_add_device(bsp_i2c_get_handle(), &cfg, &s_sccb);
    for (size_t i = 0; err == ESP_OK && i < sizeof(HALF_CLOCK) / sizeof(HALF_CLOCK[0]); i++) {
        uint8_t reg = HALF_CLOCK[i][0], want = HALF_CLOCK[i][1], bits = HALF_CLOCK[i][2], got = 0;
        err = i2c_master_transmit(s_sccb, HALF_CLOCK[i], 2, SCCB_MS);
        if (err == ESP_OK && bits) {
            err = i2c_master_transmit_receive(s_sccb, &reg, 1, &got, 1, SCCB_MS);
            if (err == ESP_OK && (got & bits) != (want & bits)) {
                ESP_LOGE(TAG, "sensor register 0x%02x reads 0x%02x, not 0x%02x", reg, got, want);
                err = ESP_FAIL;
            }
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the sensor's half pixel clock: %s", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t open_camera(void)
{
    esp_err_t ret = power_up();
    if (ret != ESP_OK) {
        log_failure("power-up", ret);
        close_camera();
        return ret;
    }
    /* Without a sensor esp_video_init succeeds but registers no device: its path isn't there. One that's there and
     * won't open is a sensor that failed to start. */
    s_fd = open(BSP_CAMERA_DEVICE, O_RDONLY);
    if (s_fd < 0) {
        ret = errno == ENOENT ? ESP_ERR_NOT_FOUND : errno == ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL;
        ESP_LOGE(TAG, "open: %d", errno);
        goto fail;
    }
    struct timeval wait = { .tv_sec = FRAME_WAIT_S };
    struct v4l2_format fmt = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    ESP_GOTO_ON_FALSE(ioctl(s_fd, VIDIOC_S_DQBUF_TIMEOUT, &wait) == 0, ESP_FAIL, fail, TAG, "DQBUF timeout");
    ESP_GOTO_ON_FALSE(ioctl(s_fd, VIDIOC_G_FMT, &fmt) == 0, ESP_FAIL, fail, TAG, "G_FMT");
    ESP_GOTO_ON_FALSE(fmt.fmt.pix.pixelformat == V4L2_PIX_FMT_YUYV && fmt.fmt.pix.width == STACKCHAN_CAMERA_W
                      && fmt.fmt.pix.height == STACKCHAN_CAMERA_H, ESP_ERR_NOT_SUPPORTED, fail, TAG,
                      "not 640x480 YUYV");
    struct v4l2_requestbuffers req = {
        .count = BUFFERS, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
    };
    if (ioctl(s_fd, VIDIOC_REQBUFS, &req) != 0) {
        ret = errno == ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL;   /* esp_video's frame buffers */
        ESP_LOGE(TAG, "REQBUFS: %d", errno);
        goto fail;
    }
    for (int i = 0; i < BUFFERS; i++) {
        struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i };
        ESP_GOTO_ON_FALSE(ioctl(s_fd, VIDIOC_QUERYBUF, &b) == 0, ESP_FAIL, fail, TAG, "QUERYBUF");
        uint8_t *mapped = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, s_fd, b.m.offset);
        s_buf[i] = mapped == MAP_FAILED ? NULL : mapped;   /* MAP_FAILED: NULL in esp_video 2.0.1 */
        s_buf_len[i] = b.length;
        ESP_GOTO_ON_FALSE(s_buf[i], ESP_ERR_NO_MEM, fail, TAG, "mmap");
        /* A whole frame's room: arm() writes the frame's last byte. */
        ESP_GOTO_ON_FALSE(b.length >= FRAME_BYTES(STACKCHAN_CAMERA_W, STACKCHAN_CAMERA_H), ESP_ERR_NOT_SUPPORTED,
                          fail, TAG, "a buffer smaller than a frame");
    }
    ret = below(half_clock());   /* never the full rate */
    if (ret != ESP_OK) {
        goto fail;
    }
    return ESP_OK;
fail:
    log_failure("camera start", ret);
    close_camera();
    return ret;
}

/* A frame the DMA cut short, by bytes the PSRAM couldn't take in time or a transfer that began mid-frame, ends at
 * VSYNC before the end of its buffer, and the driver still reports it whole. So each buffer's last byte gets a
 * marker before it's queued, written through to PSRAM, and a frame that still ends on it lost at least one byte
 * and is dropped. The marker is a V byte at one extreme and then the other on each queueing, so a real frame that
 * happens to end on one isn't dropped twice running. */
static uint8_t s_mark[BUFFERS];
/* When each buffer was last queued: a frame counts once it went into a buffer queued after the settle. */
static int64_t s_queued_at[BUFFERS];

static uint8_t *last_byte(int i)
{
    return s_buf[i] + FRAME_BYTES(STACKCHAN_CAMERA_W, STACKCHAN_CAMERA_H) - 1;
}

/* Before buffer i is queued. */
static esp_err_t arm(int i)
{
    s_queued_at[i] = esp_timer_get_time();
    s_mark[i] = s_mark[i] == 0x00 ? 0xFF : 0x00;
    *last_byte(i) = s_mark[i];
    return esp_cache_msync(last_byte(i), 1, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* After buffer i comes back (the driver has dropped the cache's copy of it, so this reads what the DMA left). */
static bool cut_short(int i)
{
    return *last_byte(i) == s_mark[i];
}

/* The first whole frame in a buffer queued SETTLE_US after the stream started and SETTLE_US after the head held
 * still (one finished earlier and dequeued late isn't settled). By the limit, whole frames that came after the
 * sensor's settle but were kept out only by the head (not yet still, or still too lately to settle) are "the head
 * didn't stop"; otherwise, and a dequeue that fails, it's the camera's ("no frame"). */
static esp_err_t grab(struct v4l2_buffer *b)
{
    int64_t start = esp_timer_get_time(), settled = start + SETTLE_US, until = settled, still_at = 0;
    int short_frames = 0;
    bool head_kept_out = false;   /* a whole frame past the sensor's settle that only the head kept out */
    for (int frames = 0;; frames++) {
        if (!still_at && stackchan_motion_still()) {
            still_at = esp_timer_get_time();
            if (still_at + SETTLE_US > until) until = still_at + SETTLE_US;   /* its last move's settle from then */
        }
        if (ioctl(s_fd, VIDIOC_DQBUF, b) != 0) {
            ESP_LOGW(TAG, "no frame came: %d of %d cut short", short_frames, frames);
            return ESP_ERR_TIMEOUT;
        }
        if (esp_timer_get_time() - start > GRAB_LIMIT_US) {
            ESP_LOGW(TAG, "no whole frame kept: %d of %d cut short%s", short_frames, frames,
                     head_kept_out ? ", the head not still in time" : "");
            return head_kept_out ? ESP_ERR_NOT_FINISHED : ESP_ERR_TIMEOUT;
        }
        if (b->index >= BUFFERS) {
            return ESP_FAIL;
        }
        bool whole = !(b->flags & V4L2_BUF_FLAG_ERROR)
                     && b->bytesused >= FRAME_BYTES(STACKCHAN_CAMERA_W, STACKCHAN_CAMERA_H)
                     && s_buf_len[b->index] >= FRAME_BYTES(STACKCHAN_CAMERA_W, STACKCHAN_CAMERA_H);
        if (whole && cut_short(b->index)) {
            whole = false;
            short_frames++;
        }
        if (!in_view()) {
            return ESP_ERR_NOT_ALLOWED;   /* the screen went dark (Sleep now) or video took it: the notice with it */
        }
        if (whole && s_queued_at[b->index] >= settled && (!still_at || s_queued_at[b->index] < until)) {
            head_kept_out = true;
        }
        if (whole && still_at && s_queued_at[b->index] >= until) {
            ESP_LOGI(TAG, "kept frame %d (%d cut short) after %d ms", frames, short_frames,
                     (int)((esp_timer_get_time() - start) / 1000));
            return ESP_OK;
        }
        if (arm(b->index) != ESP_OK || ioctl(s_fd, VIDIOC_QBUF, b) != 0) {
            return ESP_FAIL;
        }
    }
}

/* The frame (YUYV, 16-byte aligned) at the first of QUALITIES whose JPEG fits STACKCHAN_CAMERA_JPEG_MAX. */
static esp_err_t encode(const uint8_t *yuyv, int w, int h, uint8_t **jpeg, int *len, int *quality)
{
    size_t room = JPEG_ROOM(w, h);
    *jpeg = heap_caps_malloc(room, PSRAM);
    if (!*jpeg) {
        log_failure("the JPEG's buffer", ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < sizeof(QUALITIES) / sizeof(QUALITIES[0]); i++) {
        jpeg_enc_config_t cfg = DEFAULT_JPEG_ENC_CONFIG();
        cfg.width = w;
        cfg.height = h;
        cfg.src_type = JPEG_PIXEL_FORMAT_YCbYCr;
        cfg.subsampling = JPEG_SUBSAMPLE_420;
        cfg.quality = (uint8_t)QUALITIES[i];
        cfg.rotate = JPEG_ROTATE_0D;
        cfg.task_enable = false;
        jpeg_enc_handle_t enc = NULL;
        jpeg_error_t e = jpeg_enc_open(&cfg, &enc);
        int out = 0;
        if (e == JPEG_ERR_OK) {
            e = jpeg_enc_process(enc, yuyv, (int)FRAME_BYTES(w, h), *jpeg, (int)room, &out);
            jpeg_enc_close(enc);
        }
        if (e != JPEG_ERR_OK) {
            ESP_LOGW(TAG, "JPEG quality %d: error %d", QUALITIES[i], e);
            if (e == JPEG_ERR_NO_MEM) log_failure("the JPEG encoder", ESP_ERR_NO_MEM);   /* before its buffer goes */
            free(*jpeg);
            *jpeg = NULL;
            return e == JPEG_ERR_NO_MEM ? ESP_ERR_NO_MEM : ESP_FAIL;
        }
        ESP_LOGI(TAG, "JPEG quality %d: %d bytes", QUALITIES[i], out);
        if (out > 0 && out <= STACKCHAN_CAMERA_JPEG_MAX && (size_t)out < room) {
            uint8_t *smaller = heap_caps_realloc(*jpeg, (size_t)out, PSRAM);
            if (smaller) {
                *jpeg = smaller;
            }
            *len = out;
            *quality = QUALITIES[i];
            return ESP_OK;
        }
    }
    free(*jpeg);
    *jpeg = NULL;
    return ESP_ERR_INVALID_SIZE;
}

static void free_shot(shot_t *s)
{
    if (s) {
        free(s->jpeg);
        free(s->half);
        free(s);
    }
}

/* A voice call is on: its screens stay as the call has them (muse_ui.c's turn dot and pictures alike). */
static bool in_call(void)
{
#if CONFIG_MUSE_GADGET_BLE_LIVE_CALL
    if (muse_call_active()) return true;
#endif
    return muse_voice_in_call();
}

/* The privacy notice, before the sensor powers up: the screen lit (a dark one too) and TAKING A PHOTO over whatever
 * it shows, a call's screens too, until the sensor is back in reset (sensor_reset). No caption or screen changes
 * under it, so a turn goes on as it was. ESP_ERR_NOT_ALLOWED, nothing powered, if it can't be shown. */
static esp_err_t notice(void)
{
    int64_t until = esp_timer_get_time() + (int64_t)LIT_WAIT_MS * 1000;   /* the display's lock counts too */
    muse_input_wake("camera");
    int left_ms = (int)((until - esp_timer_get_time()) / 1000);
    if (!muse_ui_camera_notice_show(left_ms)) {
        return ESP_ERR_NOT_ALLOWED;   /* no UI to show it on, or the display not had in time */
    }
    bool seen;
    while (!(seen = in_view()) && esp_timer_get_time() < until) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!seen || esp_timer_get_time() > until) {   /* seen only past the deadline counts as not in time */
        muse_ui_camera_notice_hide();   /* not on the panel in time: no photo */
        return ESP_ERR_NOT_ALLOWED;
    }
    vTaskDelay(pdMS_TO_TICKS(NOTICE_MS));
    return ESP_OK;
}

static esp_err_t capture(camera_frame_t *out)
{
    if (s_stuck) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    int w = s_want_w, h = s_want_h;
    /* The kept frame's copy; jpeg_enc_process wants its input 16-byte aligned. */
    uint8_t *full = heap_caps_aligned_alloc(16, FRAME_BYTES(STACKCHAN_CAMERA_W, STACKCHAN_CAMERA_H), PSRAM);
    if (!full) {
        log_failure("the frame's copy", ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }
    s_logged = false;
    stackchan_motion_hold(true);   /* the head still from the notice until the frame is kept: no blur */
    esp_err_t err = notice();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no photo: the camera notice couldn't be shown");
    }
    if (err == ESP_OK) err = open_camera();   /* logs its own failure */
    if (err != ESP_OK) {
        stackchan_motion_hold(false);
        free(full);
        return err;
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    for (int i = 0; i < BUFFERS && err == ESP_OK; i++) {
        struct v4l2_buffer b = { .type = type, .memory = V4L2_MEMORY_MMAP, .index = i };
        err = arm(i) == ESP_OK && ioctl(s_fd, VIDIOC_QBUF, &b) == 0 ? ESP_OK : ESP_FAIL;
    }
    if (err == ESP_OK && !in_view()) {
        err = ESP_ERR_NOT_ALLOWED;   /* lost while it was set up: no stream */
    }
    bool streaming = err == ESP_OK && ioctl(s_fd, VIDIOC_STREAMON, &type) == 0;
    if (!streaming && err != ESP_ERR_NOT_ALLOWED) {
        err = err == ESP_OK && errno == ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL;   /* the DVP's buffers */
        log_failure("stream start", err);
    }
    if (!streaming) {
        stackchan_motion_hold(false);
    } else {
        struct v4l2_buffer b = { .type = type, .memory = V4L2_MEMORY_MMAP };
        err = grab(&b);
        stackchan_motion_hold(false);   /* the frame is kept, or there's none */
        if (err == ESP_OK) {
            memcpy(full, s_buf[b.index], FRAME_BYTES(STACKCHAN_CAMERA_W, STACKCHAN_CAMERA_H));
        }
        if (ioctl(s_fd, VIDIOC_STREAMOFF, &type) != 0 && ioctl(s_fd, VIDIOC_STREAMOFF, &type) != 0) {
            s_stuck = true;
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (err == ESP_OK && !in_view()) {
        err = ESP_ERR_NOT_ALLOWED;   /* the notice lost while the sensor ran, after the frame too: no photo */
    }
    bool seen = s_stuck ? sensor_reset()   /* its buffers stay with esp_video, which may still write them */
                        : close_camera();
    if (err == ESP_OK && !seen) {
        err = ESP_ERR_NOT_ALLOWED;   /* lost during the teardown: no photo either */
    }
    /* The frame buffers are gone before the JPEG's are allocated. */
    shot_t *shot = err == ESP_OK ? calloc(1, sizeof(*shot)) : NULL;
    if (err == ESP_OK && shot) {
        shot->half = heap_caps_aligned_alloc(16, FRAME_BYTES(STACKCHAN_CAMERA_W / 2, STACKCHAN_CAMERA_H / 2),
                                             PSRAM);
        err = shot->half ? ESP_OK : ESP_ERR_NO_MEM;
    } else if (err == ESP_OK) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_ERR_NO_MEM && !s_logged) log_failure("the photo's buffers", err);   /* the frame's copy still held */
    int len = 0;
    if (err == ESP_OK) {
        stackchan_camera_halve(full, STACKCHAN_CAMERA_W, STACKCHAN_CAMERA_H, shot->half);
        err = encode(w == STACKCHAN_CAMERA_W ? full : shot->half, w, h, &shot->jpeg, &len, &shot->quality);
    }
    free(full);
    if (err != ESP_OK) {
        if (!s_logged) log_failure("capture", err);
        free_shot(shot);
        return err;
    }
    *out = (camera_frame_t){ .jpeg = shot->jpeg, .len = (size_t)len, .width = w, .height = h, .priv = shot };
    return ESP_OK;
}

static void release(camera_frame_t *frame)
{
    free_shot(frame->priv);
}

static const camera_driver_t s_driver = {
    .name = "GC0308 (M5Stack Stack-Chan)",
    .max_width = STACKCHAN_CAMERA_W,
    .max_height = STACKCHAN_CAMERA_H,
    .capture = capture,
    .release = release,
};

void stackchan_camera_register(void)
{
    camera_register(&s_driver);
}

uint32_t stackchan_camera_epoch(void)
{
    return atomic_load(&s_epoch);
}

void stackchan_camera_revoke(void)
{
    atomic_fetch_add(&s_epoch, 1);
    muse_ui_image_preview_drop();   /* a preview up now comes down at the next frame */
}

esp_err_t stackchan_camera_take(int width, int height, uint32_t epoch, camera_frame_t *frame)
{
    memset(frame, 0, sizeof(*frame));
    bool full = width == STACKCHAN_CAMERA_W && height == STACKCHAN_CAMERA_H;
    if (!full && !(width == STACKCHAN_CAMERA_W / 2 && height == STACKCHAN_CAMERA_H / 2)) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Read by capture(), which camera_capture() runs on this task, the only one taking photos. */
    s_want_w = width;
    s_want_h = height;
    s_take_epoch = epoch;
    return camera_capture(frame);
}

int stackchan_camera_quality(const camera_frame_t *frame)
{
    const shot_t *s = frame->priv;
    return s ? s->quality : 0;
}

/* The owner the preview went up for still the camera's (muse_ui_image_preview's check, each frame too). */
static bool owner_is(uint32_t epoch)
{
    return atomic_load(&s_epoch) == epoch;
}

bool stackchan_camera_show(const camera_frame_t *frame, uint32_t epoch)
{
    const shot_t *s = frame->priv;
    int sw = 0, sh = 0;
    if (!s || !s->half || in_call() || atomic_load(&s_epoch) != epoch || !muse_ui_image_size(&sw, &sh) || sw <= 0
        || sh <= 0) {
        return false;
    }
    /* The half frame fitted to the screen, centred: the whole of it on the Stack-Chan's 320x240. */
    int iw = STACKCHAN_CAMERA_W / 2, ih = STACKCHAN_CAMERA_H / 2;
    int ow = sw, oh = sw * ih / iw;
    if (oh > sh) {
        oh = sh;
        ow = sh * iw / ih;
    }
    int x0 = (sw - ow) / 2, y0 = (sh - oh) / 2;
    /* Drawn whole, in one rectangle: a tap meanwhile takes all of it or none of it, never part. */
    uint8_t *px = heap_caps_malloc((size_t)ow * oh * 2, PSRAM);
    if (!px) {
        return false;
    }
    stackchan_camera_fit_rows(s->half, iw, ih, ow, oh, 0, oh, px);
    /* Up for its time, wiped by whatever draws next. */
    bool ok = muse_ui_image_preview(x0, y0, ow, oh, (const uint16_t *)px, STACKCHAN_CAMERA_SHOW_MS, owner_is, epoch);
    free(px);
    if (ok && atomic_load(&s_epoch) != epoch) {
        muse_ui_image_preview_drop();   /* revoked while it went up: its revoke's drop may have come first */
        ok = false;
    }
    if (!ok) {
        return false;
    }
    muse_ui_image_done();
    return true;
}

const char *stackchan_camera_error(esp_err_t err)
{
    return err == ESP_ERR_NO_MEM ? "camera memory allocation failed"
         : err == ESP_ERR_INVALID_STATE ? "camera busy"
         : err == ESP_ERR_NOT_FOUND ? "no camera sensor found"
         : err == ESP_ERR_NOT_SUPPORTED ? "the camera isn't sending 640x480 YUYV"
         : err == ESP_ERR_TIMEOUT ? "camera sent no frame"
         : err == ESP_ERR_INVALID_SIZE ? "photo over 150 KB even at low quality"
         : err == ESP_ERR_INVALID_RESPONSE ? "camera stuck: restart the device"
         : err == ESP_ERR_INVALID_ARG ? "resolution must be 640x480 or 320x240"
         : err == ESP_ERR_NOT_ALLOWED ? "the screen couldn't show the camera notice, so no photo was taken"
         : err == ESP_ERR_NOT_FINISHED ? "the head didn't stop, so no photo was taken"
                                      : "camera capture failed";
}

bool stackchan_camera_stuck(void)
{
    return s_stuck;
}

void stackchan_camera_off(void)
{
    atomic_store(&s_off, true);
}

#if !CONFIG_CAM_CTRL_DVP_ENABLE
/* ---- ESP-IDF's DVP controller, as esp_video creates it (linked with -Wl,--wrap=esp_cam_new_dvp_ctlr) ----
 * esp_video 2.0.1 leaves output_data_color_type 0, and the S3's LCD_CAM converts YUV to RGB whenever the output
 * differs from the input (esp_cam_ctlr_dvp_format_conversion): the sensor's format goes through unchanged. A JPEG
 * stream, an output that's set and no config at all go as they are. */
esp_err_t __real_esp_cam_new_dvp_ctlr(const esp_cam_ctlr_dvp_config_t *config, esp_cam_ctlr_handle_t *ret_handle);
esp_err_t __wrap_esp_cam_new_dvp_ctlr(const esp_cam_ctlr_dvp_config_t *config, esp_cam_ctlr_handle_t *ret_handle);

esp_err_t __wrap_esp_cam_new_dvp_ctlr(const esp_cam_ctlr_dvp_config_t *config, esp_cam_ctlr_handle_t *ret_handle)
{
    if (!config || config->pic_format_jpeg || config->output_data_color_type) {
        return __real_esp_cam_new_dvp_ctlr(config, ret_handle);
    }
    esp_cam_ctlr_dvp_config_t passthrough = *config;
    passthrough.output_data_color_type = config->input_data_color_type;
    return __real_esp_cam_new_dvp_ctlr(&passthrough, ret_handle);
}
#endif
