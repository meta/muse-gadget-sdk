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

/* The bits of ESP-IDF, the CoreS3 BSP, esp_video, V4L2, esp_new_jpeg and the
 * Muse UI that boards/stackchan_camera.c uses, for test_stackchan_camera.py.
 * Every header it includes is this one; the calls go to
 * stackchan_camera_harness.c. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdatomic.h>
#include <sys/time.h>

#define CONFIG_CAMERA_GC0308 1
#define CONFIG_CAMERA_GC0308_DVP_DEFAULT_FMT_YUV422_YUYV_640X480_16FPS 1

typedef int esp_err_t;
#define ESP_OK                   0
#define ESP_FAIL                 -1
#define ESP_ERR_NO_MEM           0x101
#define ESP_ERR_INVALID_ARG      0x102
#define ESP_ERR_INVALID_STATE    0x103
#define ESP_ERR_INVALID_SIZE     0x104
#define ESP_ERR_NOT_FOUND        0x105
#define ESP_ERR_NOT_SUPPORTED    0x106
#define ESP_ERR_TIMEOUT          0x107
#define ESP_ERR_INVALID_RESPONSE 0x108
#define ESP_ERR_NOT_FINISHED     0x10C
#define ESP_ERR_NOT_ALLOWED      0x10D
const char *esp_err_to_name(esp_err_t err);

#define ESP_LOGE(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)
/* Evaluated, so a test sees what a warning reads (a failed capture's heap line). */
#define ESP_LOGW(tag, ...) do { (void)(tag); char log_[256]; snprintf(log_, sizeof(log_), __VA_ARGS__); } while (0)
#define ESP_LOGI(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)
#define ESP_GOTO_ON_FALSE(a, err, goto_tag, tag, ...) do { if (!(a)) { ret = (err); goto goto_tag; } } while (0)

/* PSRAM allocations, counted: every one goes back by the end of a capture or a release. */
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT   2
#define MALLOC_CAP_DMA    4
#define MALLOC_CAP_INTERNAL 8
size_t heap_caps_get_free_size(unsigned caps);
size_t heap_caps_get_largest_free_block(unsigned caps);
void *fake_caps_malloc(size_t size, unsigned caps);
void *fake_caps_aligned_alloc(size_t align, size_t size, unsigned caps);
void *fake_caps_realloc(void *p, size_t size, unsigned caps);
void *fake_calloc(size_t n, size_t size);
void fake_free(void *p);
#define heap_caps_malloc fake_caps_malloc
#define heap_caps_aligned_alloc fake_caps_aligned_alloc
#define heap_caps_realloc fake_caps_realloc
#define calloc fake_calloc
#define free fake_free

int64_t esp_timer_get_time(void);

/* FreeRTOS */
#define pdMS_TO_TICKS(ms) (ms)
void vTaskDelay(uint32_t ticks);

/* The BSP: its pins, its bus and its expander's camera line. */
typedef struct esp_io_expander_s *esp_io_expander_handle_t;
struct esp_io_expander_s {
    esp_err_t (*write_output_reg)(esp_io_expander_handle_t handle, uint32_t value);
    esp_err_t (*read_output_reg)(esp_io_expander_handle_t handle, uint32_t *value);
};
typedef struct fake_i2c_bus *i2c_master_bus_handle_t;
#define BSP_CAMERA_EN (1u << 8)
#define BSP_CAMERA_DEVICE "/dev/video2"
#define IO_EXPANDER_OUTPUT 1
#define GPIO_NUM_NC (-1)
#define BSP_CAMERA_RST GPIO_NUM_NC
#define BSP_CAMERA_GPIO_XCLK GPIO_NUM_NC
#define BSP_CAMERA_PCLK 45
#define BSP_CAMERA_VSYNC 46
#define BSP_CAMERA_HSYNC 38
#define BSP_CAMERA_D0 39
#define BSP_CAMERA_D1 40
#define BSP_CAMERA_D2 41
#define BSP_CAMERA_D3 42
#define BSP_CAMERA_D4 15
#define BSP_CAMERA_D5 16
#define BSP_CAMERA_D6 48
#define BSP_CAMERA_D7 47
#define BSP_CAMERA_XCLK_CLOCK_MHZ 20
i2c_master_bus_handle_t bsp_i2c_get_handle(void);
/* driver/i2c_master.h: a device on the BSP's bus (the sensor's SCCB, for its clock divider). */
typedef struct fake_i2c_dev *i2c_master_dev_handle_t;
#define I2C_ADDR_BIT_LEN_7 0
typedef struct { int dev_addr_length; uint16_t device_address; uint32_t scl_speed_hz; } i2c_device_config_t;
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg,
                                    i2c_master_dev_handle_t *ret);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *buf, size_t len, int timeout_ms);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *wr, size_t wr_len, uint8_t *rd,
                                      size_t rd_len, int timeout_ms);
esp_io_expander_handle_t bsp_io_expander_init(void);
esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t handle, uint32_t pin_num_mask, int dir);
esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t handle, uint32_t pin_num_mask, uint32_t level);
/* muse_pmu.h */
esp_err_t muse_pmu_ldo_on(uint8_t vreg, uint8_t vsel, uint8_t ldo0);

/* esp_video */
typedef struct {
    struct { bool init_sccb; i2c_master_bus_handle_t i2c_handle; uint32_t freq; } sccb_config;
    int reset_pin, pwdn_pin;
    struct { uint8_t data_width; int data_io[8]; int vsync_io, de_io, pclk_io, xclk_io; } dvp_pin;
    uint32_t xclk_freq;
} esp_video_init_dvp_config_t;
typedef struct { const esp_video_init_dvp_config_t *dvp; } esp_video_init_config_t;
esp_err_t esp_video_init(const esp_video_init_config_t *config);
esp_err_t esp_video_deinit(void);

/* V4L2 */
enum {
    VIDIOC_G_FMT = 1, VIDIOC_S_FMT, VIDIOC_REQBUFS, VIDIOC_QUERYBUF, VIDIOC_QBUF,
    VIDIOC_DQBUF, VIDIOC_STREAMON, VIDIOC_STREAMOFF, VIDIOC_S_DQBUF_TIMEOUT,
};
#define V4L2_BUF_TYPE_VIDEO_CAPTURE 1
#define V4L2_MEMORY_MMAP            1
#define V4L2_PIX_FMT_YUYV           0x56595559
#define V4L2_PIX_FMT_UYVY           0x59565955
#define V4L2_BUF_FLAG_ERROR         0x40
struct v4l2_pix_format { uint32_t width, height, pixelformat; };
struct v4l2_format { uint32_t type; union { struct v4l2_pix_format pix; } fmt; };
struct v4l2_requestbuffers { uint32_t count, type, memory; };
struct v4l2_buffer {
    uint32_t index, type, bytesused, flags, memory;
    union { uint32_t offset; } m;
    uint32_t length;
};

/* POSIX calls the driver makes on the video device. */
#define O_RDONLY   0
#define PROT_READ  1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_FAILED NULL   /* as esp_video's sys/mman.h has it */
int fake_open(const char *path, int flags);
int fake_close(int fd);
int fake_ioctl(int fd, unsigned long request, void *arg);
void *fake_mmap(void *addr, size_t len, int prot, int flags, int fd, long offset);
#define open fake_open
#define close fake_close
#define ioctl fake_ioctl
#define mmap fake_mmap

/* ESP-IDF's DVP controller (esp_cam_ctlr_dvp.h), as far as the camera's wrap of its creation goes. */
typedef enum { CAM_CTLR_COLOR_RGB565 = 0x50424752, CAM_CTLR_COLOR_YUV422_YUYV = 0x56595559 } cam_ctlr_color_t;
typedef struct { int unused; } esp_cam_ctlr_dvp_pin_config_t;
typedef struct esp_cam_ctlr *esp_cam_ctlr_handle_t;
typedef struct esp_cam_ctlr_dvp_config {
    int ctlr_id;
    int clk_src;
    uint32_t h_res, v_res;
    cam_ctlr_color_t input_data_color_type;
    cam_ctlr_color_t output_data_color_type;
    int conv_std, input_range, output_range;
    uint32_t cam_data_width;
    struct {
        uint32_t bit_swap_en : 1;
        uint32_t byte_swap_en : 1;
        uint32_t bk_buffer_dis : 1;
        uint32_t pin_dont_init : 1;
        uint32_t pic_format_jpeg : 1;
        uint32_t external_xtal : 1;
    };
    uint32_t dma_burst_size;
    uint32_t xclk_freq;
    const esp_cam_ctlr_dvp_pin_config_t *pin;
} esp_cam_ctlr_dvp_config_t;

/* esp_cache.h: a write-back of the cache's lines, recorded by the harness. */
#define ESP_CACHE_MSYNC_FLAG_INVALIDATE (1u << 0)
#define ESP_CACHE_MSYNC_FLAG_UNALIGNED  (1u << 1)
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M    (1u << 2)
#define ESP_CACHE_MSYNC_FLAG_DIR_M2C    (1u << 3)
esp_err_t esp_cache_msync(void *addr, size_t size, int flags);

/* esp_new_jpeg's encoder */
typedef enum { JPEG_ERR_OK = 0, JPEG_ERR_FAIL = -1, JPEG_ERR_NO_MEM = -2 } jpeg_error_t;
typedef enum { JPEG_PIXEL_FORMAT_YCbYCr = 0x56595559, JPEG_PIXEL_FORMAT_RGB888 = 1 } jpeg_pixel_format_t;
typedef enum { JPEG_SUBSAMPLE_GRAY = 0, JPEG_SUBSAMPLE_420 = 3 } jpeg_subsampling_t;
typedef enum { JPEG_ROTATE_0D = 0 } jpeg_rotate_t;
typedef struct {
    int width, height;
    jpeg_pixel_format_t src_type;
    jpeg_subsampling_t subsampling;
    uint8_t quality;
    jpeg_rotate_t rotate;
    bool task_enable;
    uint8_t hfm_task_priority, hfm_task_core;
} jpeg_enc_config_t;
#define DEFAULT_JPEG_ENC_CONFIG() { .width = 320, .height = 240, .src_type = JPEG_PIXEL_FORMAT_RGB888, \
    .subsampling = JPEG_SUBSAMPLE_GRAY, .quality = 40, .rotate = JPEG_ROTATE_0D, .task_enable = true, \
    .hfm_task_priority = 13, .hfm_task_core = 1 }
typedef void *jpeg_enc_handle_t;
jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *info, jpeg_enc_handle_t *jpeg_enc);
jpeg_error_t jpeg_enc_process(const jpeg_enc_handle_t jpeg_enc, const uint8_t *in_buf, int inbuf_size,
                              uint8_t *out_buf, int outbuf_size, int *out_size);
jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t jpeg_enc);

/* The board and the UI (muse_board.h, muse_input.h, muse_lvgl_hold.h, muse_ui.h, muse_voice.h) */
void muse_input_wake(const char *why);
bool muse_voice_in_call(void);
bool muse_lvgl_hold_stopped(void);
bool muse_ui_dark(void);
bool muse_ui_camera_notice_show(int wait_ms);
bool muse_ui_camera_notice_shown(void);
void muse_ui_camera_notice_lost(void);
void muse_ui_camera_notice_hide(void);
bool muse_ui_image_size(int *w, int *h);
bool muse_ui_image_preview(int x, int y, int w, int h, const uint16_t *pixels, int show_ms,
                           bool (*current)(uint32_t token), uint32_t token);
void muse_ui_image_preview_drop(void);
void muse_ui_image_done(void);
