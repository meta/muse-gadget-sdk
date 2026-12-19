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

/* boards/stackchan_camera.c for test_stackchan_camera.py, against a scripted
 * BSP, esp_video device, JPEG encoder and screen: the notice is up before the
 * sensor leaves reset and goes only once it's back in reset (a reset that
 * fails keeps it up and the camera off), the frame kept is the first after the
 * settling time, esp_video started once and kept, a normal teardown leaves the
 * stream stopped, the device closed and the sensor in reset (a stream that
 * won't stop keeps its device and buffers), none of a photo's own allocations
 * stays once released, the quality steps down to the first JPEG within 150 KB, a
 * 320x240 photo is the frame halved, and the on-screen copy fills the 320x240
 * panel, drawn whole, for 10 s. */
#include <assert.h>

#include "stackchan_camera_fakes.h"
#include "stackchan_camera.h"

#define W 640
#define H 480
#define FD 7
#define FRAME_US 62500   /* 16 fps */

static int64_t now_us;
static bool revoke_in_head_start, latch_preset;   /* an owner change in the notice's 150 ms; P1_0 high from before */
static int dqbuf_fail_at = -1;   /* this frame's dequeue fails (the driver's timeout) */
static int short_from = -1;      /* every frame from this one cut short */
static int live_allocs;
static char order[256];   /* in order: N notice up, n down, S sensor out of reset, R into reset */
static bool sensor = true, video_started, dev_open, sensor_running, call_on;   /* esp_video started; its device open */
static int starts, inits, opens, closes, streamons, streamoffs, resets_low;
static int64_t stream_start_us, kept_at_us;
static int frame_no;
static uint8_t buffers[2][W * H * 2];
static bool streamon_fails;
static bool motion_held;   /* board_m5stack_stackchan.c's motion hold */
static int holds;
/* Frames the DMA cut short (bytes lost: it ended at VSYNC before the buffer's end): one by number, or all. */
static int short_frame = -1;
static bool all_short, small_buffer;
/* The cache write-backs of each buffer's last byte (the marker), in order: which buffer, and the byte. */
static int msyncs, msync_buf[256], msync_streaming[256];
/* The driver's queue: the buffers queued, in order, each armed (its mark written back) since it last came back. */
static int fifo[2], fifo_n;
static bool armed[2], in_queue[2];
static int late_at_frame = -1;    /* a frame dequeued late, past the settle: it was queued before it */
static bool streamoff_fails;      /* the stream won't stop: its buffers stay the driver's */
static uint8_t msync_val[256];
static uint32_t pixfmt = V4L2_PIX_FMT_YUYV;
static int quality_bytes_640 = 1800, quality_bytes_320 = 700;   /* the fake JPEG's size: quality times this */
static int encodes, last_quality, enc_w, enc_h;
static const uint8_t *enc_in;
static bool enc_aligned;
static uint8_t enc_copy[W * H * 2];
static bool notice_up, reset_fails, reqbufs_nomem, ui_ready = true, dark, stays_dark, dark_at_settle, pmu_fails;
/* The notice on the panel: its frame confirmed (never, with notice_unseen), lost since (latched by the screen going
 * dark after it showed, or set by a case), the display's lock not had in time (display_busy). */
static bool notice_unseen, notice_lost, dark_at_show, display_busy;
static int64_t notice_at, notice_late_us;   /* when it was shown; its frame confirmed only this long after */
static int64_t show_cost_us;                /* the display lock's wait at the show */
static bool open_fails;                      /* a sensor detected, its device won't open */
static esp_err_t video_init_err = ESP_OK;    /* esp_video_init's, after it started */
static int blink_at_frame = -1;   /* the screen dark and lit again between two samples, at this frame */
static bool lost_after_keep;      /* the notice lost once the frame is kept, before the sensor's reset */
static int ldo_calls;
static bool off_at_settle;
static int wakes, draws, drawn_rows, dones, hide_after_ms = -1, image_w = 320, image_h = 240;
static int preview_drops, revoke_at_frame = -1;
static bool revoke_in_preview;   /* an owner change as the preview goes up */
static uint8_t screen[240][320][2];
static bool draw_fails;

static void note(char c)
{
    size_t n = strlen(order);
    assert(n + 1 < sizeof(order));
    order[n] = c;
    order[n + 1] = 0;
}

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "err";
}

/* ---- memory ---- */

#define MAX_ALLOCS 64
static void *allocs[MAX_ALLOCS];

static void *track(void *p)
{
    if (!p) return NULL;
    for (int i = 0; i < MAX_ALLOCS; i++) {
        if (!allocs[i]) {
            allocs[i] = p;
            live_allocs++;
            return p;
        }
    }
    assert(!"too many allocations");
    return p;
}

static bool untrack(void *p)
{
    for (int i = 0; p && i < MAX_ALLOCS; i++) {
        if (allocs[i] == p) {
            allocs[i] = NULL;
            live_allocs--;
            return true;
        }
    }
    return false;
}

#undef calloc
#undef free
void *fake_caps_malloc(size_t size, unsigned caps)
{
    assert(caps & MALLOC_CAP_SPIRAM);   /* frames and JPEGs live in PSRAM */
    return track(malloc(size));
}

void *fake_caps_aligned_alloc(size_t align, size_t size, unsigned caps)
{
    assert(caps & MALLOC_CAP_SPIRAM);
    void *p = NULL;
    return posix_memalign(&p, align, size) == 0 ? track(p) : NULL;
}

void *fake_caps_realloc(void *p, size_t size, unsigned caps)
{
    assert(caps & MALLOC_CAP_SPIRAM);
    untrack(p);
    return track(realloc(p, size));
}

/* The internal DMA heap a failed capture logs. */
static int heap_reads;
size_t heap_caps_get_free_size(unsigned caps)
{
    assert(caps == (MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    heap_reads++;
    return 28 * 1024;
}

size_t heap_caps_get_largest_free_block(unsigned caps)
{
    assert(caps == (MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) || caps == MALLOC_CAP_SPIRAM);
    heap_reads++;
    return caps == MALLOC_CAP_SPIRAM ? 4 * 1024 * 1024 : 18 * 1024;
}

void *fake_calloc(size_t n, size_t size)
{
    return track(calloc(n, size));
}

void fake_free(void *p)
{
    untrack(p);
    free(p);
}

/* ---- time ---- */

int64_t esp_timer_get_time(void)
{
    return now_us;
}

void stackchan_camera_revoke(void);
void vTaskDelay(uint32_t ticks)
{
    now_us += (int64_t)ticks * 1000;
    if (revoke_in_head_start && ticks == 150) {   /* the notice's head start (NOTICE_MS) */
        revoke_in_head_start = false;
        stackchan_camera_revoke();
    }
}

/* ---- the BSP and esp_video ---- */

/* The AW9523: the chip's two output latches, and the BSP driver's copy of them, stale: it says the body's 5 V switch
 * (P0_1) is closed, the chip has it open. The camera's line is P1_0, beside another P1 output high (P1_7, the body's
 * boost). A write can land and still report a failure. */
static uint8_t aw_p0 = 0x04, aw_p1 = 0x80;
static const uint32_t out_copy = 0x0006;
static bool high_lands_but_fails, high_ignored, sensor_dark_on_set;
static bool lost_at_high, lost_at_low, aw_add_fails, aw_reads_fail;   /* the notice lost at a high or low write; no AW handle */
static int aw_adds, high_writes;
static struct fake_i2c_dev aw;

static void p1_written(uint8_t v)
{
    bool was = sensor_running;
    if (!(v & 1) && reset_fails) v |= 1;      /* the low write that never lands */
    if ((v & 1) && !was) {
        high_writes++;
        if (lost_at_high) notice_lost = true;   /* the screen went dark during this attempt */
    }
    if (!(v & 1) && was && lost_at_low) notice_lost = true;   /* and during the teardown */
    if ((v & 1) && !was && high_ignored) v &= (uint8_t)~1u;
    aw_p1 = v;
    sensor_running = aw_p1 & 1;
    if (!was && sensor_running) {
        assert(notice_up && !dark && !dev_open);   /* out of reset only with the notice in view */
        starts++;
        note('S');
    }
    if (was && !sensor_running) {
        resets_low++;
        note('R');
    }
}

/* The driver's whole-register writer: never the camera's (it would write P0 from the stale copy). */
static esp_err_t write_out(esp_io_expander_handle_t io, uint32_t value)
{
    (void)io;
    (void)value;
    assert(!"the camera writes the chip's P1 latch itself");
    return ESP_FAIL;
}

static esp_err_t read_out(esp_io_expander_handle_t io, uint32_t *value)
{
    (void)io;
    *value = out_copy;
    return ESP_OK;
}

static struct esp_io_expander_s expander = { .write_output_reg = write_out, .read_output_reg = read_out };

static struct fake_i2c_bus { int unused; } bus;

i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    return &bus;
}

esp_io_expander_handle_t bsp_io_expander_init(void)
{
    return &expander;
}

/* The BSP's camera supply, as bsp_feature_enable() sets it: ALDO3 (0x94) at 3.3 V, BLDO1, BLDO2 and ALDO3 on. */
esp_err_t muse_pmu_ldo_on(uint8_t vreg, uint8_t vsel, uint8_t ldo0)
{
    assert(vreg == 0x94 && vsel == 28 && ldo0 == 0x34 && notice_up && (!sensor_running || latch_preset));
    ldo_calls++;
    if (sensor_dark_on_set) dark = true;   /* Sleep now, during the notice's head start */
    return pmu_fails ? ESP_ERR_INVALID_STATE : ESP_OK;   /* no PMU attached: not "busy" for the camera */
}

static esp_err_t set_dir_err = ESP_OK;
esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t handle, uint32_t pin_num_mask, int dir)
{
    assert(handle == &expander && pin_num_mask == BSP_CAMERA_EN && dir == IO_EXPANDER_OUTPUT);
    return set_dir_err;
}

/* The driver's level setter writes the whole register from its copy too: never the camera's. */
esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t handle, uint32_t pin_num_mask, uint32_t level)
{
    (void)handle;
    (void)pin_num_mask;
    (void)level;
    assert(!"the camera writes the chip's P1 latch itself");
    return ESP_FAIL;
}

esp_err_t esp_video_init(const esp_video_init_config_t *config)
{
    const esp_video_init_dvp_config_t *d = config->dvp;
    assert(sensor_running && !video_started && d && !d->sccb_config.init_sccb && d->sccb_config.i2c_handle == &bus);
    assert(d->sccb_config.freq == 100000 && d->reset_pin == -1 && d->pwdn_pin == -1 && d->dvp_pin.data_width == 8);
    assert(d->dvp_pin.data_io[0] == 39 && d->dvp_pin.data_io[7] == 47 && d->dvp_pin.vsync_io == 46);
    assert(d->dvp_pin.de_io == 38 && d->dvp_pin.pclk_io == 45 && d->dvp_pin.xclk_io == -1);
    assert(d->xclk_freq == 20000000);
    inits++;   /* once, at the first capture: never again, even after a start that failed */
    video_started = video_init_err == ESP_OK;
    return video_init_err;
}

/* ---- the sensor's registers (page 0), over its SCCB ---- */

static uint8_t regs[256];
static int sccb_devs, sccb_adds, sccb_transfers, sccb_writes, sccb_fail_at = -1, sccb_ignores = -1;
static int sccb_ignores_val = -1;   /* a write of this value to sccb_ignores is the one ignored (-1: any) */
static bool sccb_add_fails, before_stream;   /* opened, not yet streaming */
static struct fake_i2c_dev { int unused; } sccb;

/* What the init table leaves, as at each open: a soft reset (0x28 back to 0), then its AEC steps, AEC on. */
static void sensor_table(void)
{
    static const uint8_t table[][2] = { { 0x28, 0x00 }, { 0xd2, 0x90 }, { 0xe2, 0x00 }, { 0xe3, 0x7d },
                                        { 0xe4, 0x02 }, { 0xe5, 0x71 }, { 0xe6, 0x02 }, { 0xe7, 0x71 },
                                        { 0xe8, 0x02 }, { 0xe9, 0x71 }, { 0xea, 0x02 }, { 0xeb, 0x71 } };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) regs[table[i][0]] = table[i][1];
    regs[0xfe] = 0x01;   /* left on page 1, so a missing page select shows */
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b, const i2c_device_config_t *cfg,
                                    i2c_master_dev_handle_t *ret)
{
    if (cfg->device_address == 0x58) {   /* the AW9523 */
        assert(b == &bus && cfg->dev_addr_length == I2C_ADDR_BIT_LEN_7 && cfg->scl_speed_hz == 400000);
        if (aw_add_fails) return ESP_ERR_NO_MEM;
        aw_adds++;
        *ret = &aw;
        return ESP_OK;
    }
    assert(b == &bus && cfg->device_address == 0x21 && cfg->dev_addr_length == I2C_ADDR_BIT_LEN_7);
    assert(cfg->scl_speed_hz == 100000 && sensor_running && before_stream);
    sccb_adds++;
    if (sccb_add_fails) return ESP_FAIL;
    sccb_devs++;
    *ret = &sccb;
    return ESP_OK;
}


esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *buf, size_t len, int timeout_ms)
{
    if (d == &aw) {
        assert(len == 2 && timeout_ms > 0 && buf[0] == 0x03);   /* P1 only: P0 (the body's switch) never */
        bool rising = (buf[1] & 1) && !sensor_running;
        p1_written(buf[1]);
        return rising && high_lands_but_fails ? ESP_FAIL : ESP_OK;
    }
    assert(d == &sccb && len == 2 && timeout_ms > 0 && before_stream);
    if (sccb_transfers++ == sccb_fail_at) return ESP_ERR_TIMEOUT;
    uint8_t reg = buf[0], val = buf[1];
    if (sccb_writes++ == 0) assert(reg == 0xfe && val == 0x00);   /* page 0 first */
    if (reg == 0x28 || (reg >= 0xe2 && reg <= 0xeb)) {
        assert(regs[0xfe] == 0x00 && regs[0xd2] == 0x10);   /* page 0, AEC off while its steps change */
    }
    if (reg == 0xd2 && val == 0x90) {
        assert(regs[0x28] == 0x11 && regs[0xeb] == 0x3b);   /* AEC back on only after them */
    }
    if (reg != sccb_ignores || (sccb_ignores_val >= 0 && val != sccb_ignores_val)) regs[reg] = val;
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *wr, size_t wr_len, uint8_t *rd,
                                      size_t rd_len, int timeout_ms)
{
    if (d == &aw) {
        assert(wr_len == 1 && rd_len == 1 && timeout_ms > 0 && (wr[0] == 0x02 || wr[0] == 0x03));
        if (aw_reads_fail) return ESP_ERR_TIMEOUT;   /* a wedged bus */
        *rd = wr[0] == 0x02 ? aw_p0 : aw_p1;
        return ESP_OK;
    }
    assert(d == &sccb && wr_len == 1 && rd_len == 1 && timeout_ms > 0 && before_stream);
    if (sccb_transfers++ == sccb_fail_at) return ESP_ERR_TIMEOUT;
    *rd = regs[wr[0]];
    return ESP_OK;
}

int fake_open(const char *path, int flags)
{
    assert(video_started && !dev_open && sensor_running && strcmp(path, "/dev/video2") == 0 && flags == O_RDONLY);
    if (!sensor || open_fails) {   /* esp_video_init found no sensor: no device; or one that won't start */
        errno = !sensor ? ENOENT : EIO;
        return -1;
    }
    sensor_table();   /* each open applies the init table again */
    sccb_writes = 0;
    before_stream = true;
    opens++;
    dev_open = true;
    return FD;
}

int fake_close(int fd)
{
    assert(fd == FD && dev_open);
    closes++;
    dev_open = false;
    before_stream = false;
    fifo_n = 0;   /* its buffers freed, queued or not */
    in_queue[0] = in_queue[1] = armed[0] = armed[1] = false;
    return 0;
}

static void fill_frame(uint8_t *b, int n)
{
    /* Y rises along the row (with the frame number), U down the column, V with the frame. */
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x += 2) {
            uint8_t *p = b + ((size_t)y * W + x) * 2;
            p[0] = (uint8_t)(x + n);
            p[1] = (uint8_t)y;
            p[2] = (uint8_t)(x + 1 + n);
            p[3] = (uint8_t)(n * 7);
        }
    }
}

int fake_ioctl(int fd, unsigned long request, void *arg)
{
    assert(fd == FD && dev_open && sensor_running);
    struct v4l2_buffer *b = arg;
    struct v4l2_format *f = arg;
    switch (request) {
    case VIDIOC_S_DQBUF_TIMEOUT:
        return 0;
    case VIDIOC_G_FMT:
        f->fmt.pix.width = W;
        f->fmt.pix.height = H;
        f->fmt.pix.pixelformat = pixfmt;
        return 0;
    case VIDIOC_REQBUFS:
        if (reqbufs_nomem) {
            errno = ENOMEM;
            return -1;
        }
        return 0;
    case VIDIOC_QUERYBUF:
        assert(b->index < 2);
        b->length = sizeof(buffers[0]) - (small_buffer && b->index == 1 ? 2 : 0);
        b->m.offset = b->index;
        return 0;
    case VIDIOC_QBUF:
        assert(b->index < 2 && !in_queue[b->index] && armed[b->index]);   /* armed before it's queued, once */
        armed[b->index] = false;
        in_queue[b->index] = true;
        fifo[fifo_n++] = (int)b->index;
        return 0;
    case VIDIOC_STREAMON:
        /* Only at half the pixel clock, with the exposure steps to match, AEC on; the SCCB device kept. */
        assert(regs[0x28] == 0x11 && regs[0xe2] == 0x00 && regs[0xe3] == 0x3f && regs[0xd2] == 0x90);
        for (int r = 0xe4; r <= 0xeb; r += 2) assert(regs[r] == 0x01 && regs[r + 1] == 0x3b);
        assert(sccb_devs == 1);   /* kept */
        before_stream = false;
        if (streamon_fails) {
            errno = ENOMEM;   /* the DVP's buffers */
            return -1;
        }
        streamons++;
        stream_start_us = now_us;
        frame_no = 0;
        return 0;
    case VIDIOC_DQBUF: {
        assert(motion_held);   /* still while the frames come */
        now_us += FRAME_US;
        if (frame_no == dqbuf_fail_at) {   /* the driver's wait for a frame timed out */
            errno = EAGAIN;
            return -1;
        }
        if (dark_at_settle && now_us - stream_start_us > 500000) dark = true;   /* Sleep now, mid-settle */
        if (frame_no == blink_at_frame) notice_lost = true;   /* dark and lit again since the last sample */
        if (frame_no == revoke_at_frame) stackchan_camera_revoke();   /* the owner changed (a forget) */
        if (off_at_settle && now_us - stream_start_us > 500000) {
            off_at_settle = false;
            stackchan_camera_off();   /* the board's power-off, on another task */
        }
        if (frame_no == late_at_frame) now_us += 1500000;   /* dequeued late: its frame is from before */
        assert(fifo_n > 0);   /* only a queued buffer comes back */
        b->index = (uint32_t)fifo[0];
        fifo[0] = fifo[1];
        fifo_n--;
        in_queue[b->index] = false;
        b->bytesused = sizeof(buffers[0]);   /* the driver reports it whole either way */
        b->flags = 0;
        uint8_t *last = &buffers[b->index][sizeof(buffers[0]) - 1], before = *last;
        fill_frame(buffers[b->index], frame_no);
        if (all_short || frame_no == short_frame || (short_from >= 0 && frame_no >= short_from)) {
            *last = before;   /* the last byte never came */
        }
        frame_no++;
        kept_at_us = now_us;
        return 0;
    }
    case VIDIOC_STREAMOFF:
        assert(!motion_held);   /* the frame kept (or none): the head moves on */
        if (lost_after_keep) notice_lost = true;
        streamoffs++;
        if (streamoff_fails) return -1;   /* the queue stays the driver's */
        fifo_n = 0;
        in_queue[0] = in_queue[1] = false;
        return 0;
    default:
        assert(!"unexpected ioctl");
        return -1;
    }
}

void *fake_mmap(void *addr, size_t len, int prot, int flags, int fd, long offset)
{
    (void)addr;
    assert(len <= sizeof(buffers[0]) && prot == (PROT_READ | PROT_WRITE) && flags == MAP_SHARED && fd == FD);
    return buffers[offset];
}

esp_err_t esp_cache_msync(void *addr, size_t size, int flags)
{
    assert(size == 1 && flags == (ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED));
    assert(dev_open && sensor_running);
    int buf = addr == &buffers[0][sizeof(buffers[0]) - 1] ? 0 : addr == &buffers[1][sizeof(buffers[0]) - 1] ? 1 : -1;
    assert(buf >= 0 && "the marker is each buffer's last byte");
    assert(!in_queue[buf]);   /* only a buffer the camera holds */
    armed[buf] = true;
    if (msyncs < 256) {   /* the first of each run (reset_marks() starts one) */
        msync_buf[msyncs] = buf;
        msync_val[msyncs] = *(uint8_t *)addr;
        msync_streaming[msyncs] = streamons;
    }
    msyncs++;
    return ESP_OK;
}

/* ---- the encoder ---- */

static jpeg_enc_config_t s_cfg;
static int handles;

jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *info, jpeg_enc_handle_t *jpeg_enc)
{
    assert(info->src_type == JPEG_PIXEL_FORMAT_YCbYCr && info->subsampling == JPEG_SUBSAMPLE_420);
    assert(info->rotate == JPEG_ROTATE_0D && !info->task_enable);
    assert(!dev_open && (!sensor_running || reset_fails));   /* the camera is off before any encoding */
    s_cfg = *info;
    handles++;
    *jpeg_enc = &s_cfg;
    return JPEG_ERR_OK;
}

jpeg_error_t jpeg_enc_process(const jpeg_enc_handle_t jpeg_enc, const uint8_t *in_buf, int inbuf_size,
                              uint8_t *out_buf, int outbuf_size, int *out_size)
{
    assert(jpeg_enc == &s_cfg);
    assert(inbuf_size == s_cfg.width * s_cfg.height * 2);
    encodes++;
    last_quality = s_cfg.quality;
    enc_w = s_cfg.width;
    enc_h = s_cfg.height;
    enc_in = in_buf;
    enc_aligned = ((uintptr_t)in_buf & 15) == 0;
    memcpy(enc_copy, in_buf, (size_t)inbuf_size);
    int n = s_cfg.quality * (s_cfg.width == W ? quality_bytes_640 : quality_bytes_320);
    if (n > outbuf_size) n = outbuf_size;   /* what fits: never accepted as the photo */
    memset(out_buf, s_cfg.quality, (size_t)n);
    *out_size = n;
    return JPEG_ERR_OK;
}

jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t jpeg_enc)
{
    assert(jpeg_enc == &s_cfg && handles > 0);
    handles--;
    return JPEG_ERR_OK;
}

/* ---- the head: board_m5stack_stackchan.c's motion hold ---- */

static bool head_moving;   /* a motion task that never takes the hold */
static int64_t head_still_after_us;   /* or takes it only this long after the stream started */
void stackchan_motion_hold(bool on)
{
    if (on) holds++;
    motion_held = on;
}

bool stackchan_motion_still(void)
{
    assert(motion_held);
    return !head_moving && (!head_still_after_us || now_us - stream_start_us >= head_still_after_us);
}

/* ---- the screen ---- */

void muse_input_wake(const char *why)
{
    assert(!strcmp(why, "camera") && (!sensor_running || latch_preset) && motion_held);   /* the head still from the notice on */
    wakes++;
    if (!stays_dark) dark = false;   /* lit by the input task soon after: here at once */
}

bool muse_ui_dark(void)
{
    return dark;
}

bool muse_lvgl_hold_stopped(void)
{
    return false;   /* as on the Stack-Chan: nothing stops its LVGL (its screen-off doesn't) */
}

bool muse_ui_camera_notice_show(int wait_ms)
{
    assert((!sensor_running || latch_preset) && wait_ms > 0 && wait_ms <= 1500);   /* up before power, within 1.5 s */
    if (!ui_ready || display_busy) return false;
    notice_up = true;
    notice_lost = false;
    dark_at_show = dark;
    now_us += show_cost_us;
    notice_at = now_us;
    note('N');
    return true;
}

bool muse_ui_camera_notice_shown(void)
{
    if (dark && !dark_at_show) notice_lost = true;   /* dark since it showed: lost until the next show */
    if (!dark) dark_at_show = false;
    if (notice_late_us && now_us < notice_at + notice_late_us) return false;
    /* Never while dark: muse_ui's own check, which test_camera_preview drives. */
    return notice_up && !notice_lost && !notice_unseen && !dark;
}

void muse_ui_camera_notice_lost(void)
{
    notice_lost = true;
}

void muse_ui_camera_notice_hide(void)
{
    assert(notice_up && !sensor_running && (!dev_open || streamoff_fails));   /* down once in reset */
    notice_up = false;
    note('n');
}

bool muse_voice_in_call(void)
{
    return call_on;
}

bool muse_ui_image_size(int *w, int *h)
{
    *w = image_w;
    *h = image_h;
    return true;
}

void muse_ui_image_preview_drop(void)
{
    preview_drops++;
}

bool muse_ui_image_preview(int x, int y, int w, int h, const uint16_t *pixels, int show_ms,
                           bool (*current)(uint32_t token), uint32_t token)
{
    assert(current && current(token) == (token == stackchan_camera_epoch()));   /* the camera's owner check */
    if (draw_fails || !current(token)) return false;
    hide_after_ms = show_ms;   /* its time on screen, published with it */
    assert(x >= 0 && y >= 0 && x + w <= image_w && y + h <= image_h && w > 0 && h > 0);
    const uint8_t *p = (const uint8_t *)pixels;
    for (int r = 0; r < h; r++) {
        if (image_w == 320 && image_h == 240) memcpy(screen[y + r][x], p + (size_t)r * w * 2, (size_t)w * 2);
    }
    draws++;
    drawn_rows += h;
    if (revoke_in_preview) stackchan_camera_revoke();
    return true;
}

void muse_ui_image_done(void)
{
    dones++;
}

/* ---- the checks ---- */

static void reset_marks(void)
{
    order[0] = 0;
    starts = opens = closes = streamons = streamoffs = resets_low = encodes = ldo_calls = 0;
    wakes = draws = drawn_rows = dones = msyncs = 0;
    hide_after_ms = -1;
}

/* The camera is off and nothing of a capture is left once it's released. */
static void assert_idle(void)
{
    assert(!dev_open && !sensor_running && handles == 0 && !notice_up && !motion_held && inits <= 1);
    assert(aw_p0 == 0x04 && (aw_p1 & 0x80) && aw_adds == 1);   /* the switch as the chip had it, P1_7 kept */
    assert(opens == closes);
}

/* ---- ESP-IDF's DVP controller: what esp_video's creation of it reaches ---- */

esp_err_t __wrap_esp_cam_new_dvp_ctlr(const esp_cam_ctlr_dvp_config_t *config, esp_cam_ctlr_handle_t *ret_handle);
esp_err_t __real_esp_cam_new_dvp_ctlr(const esp_cam_ctlr_dvp_config_t *config, esp_cam_ctlr_handle_t *ret_handle);
esp_err_t __real_esp_cam_new_dvp_ctlr(const esp_cam_ctlr_dvp_config_t *config, esp_cam_ctlr_handle_t *ret_handle)
{
    (void)config;
    (void)ret_handle;
    return ESP_FAIL;   /* the wrap links against it; esp_video's creation isn't run here */
}


/* The board's power-off, run on its own (it lasts until a restart): a capture under way ends at its next frame,
 * torn down, and none starts after. */
static int powering_off(void)
{
    stackchan_camera_register();
    camera_frame_t f;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK);
    camera_release(&f);
    reset_marks();
    off_at_settle = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "NSRn") && encodes == 0);
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && starts == 0 && ldo_calls == 0);
    assert(live_allocs == 0);
    assert_idle();
    puts("ok");
    return 0;
}

/* A stream that won't stop: its buffers stay esp_video's (no close, no deinit, which would free what it may still
 * write), the sensor back into reset and the notice gone; then off until a restart. Its own run, as it lasts. */
static int streamoff_failing(void)
{
    stackchan_camera_register();
    camera_frame_t f;
    streamoff_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_INVALID_RESPONSE && stackchan_camera_stuck());
    assert(streamoffs == 2 && closes == 0 && dev_open && !sensor_running && !notice_up);
    assert(!strcmp(order, "NSRn") && live_allocs == 0 && encodes == 0);
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_INVALID_RESPONSE && starts == 0);
    puts("ok");
    return 0;
}

/* esp_video's first start failing part-way, out of memory: that error now, the sensor back in reset; then off until
 * a restart, never started again (esp_video doesn't undo its partial start). Its own run, as it lasts. */
static int video_init_failing(void)
{
    stackchan_camera_register();
    camera_frame_t f;
    video_init_err = ESP_ERR_NO_MEM;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NO_MEM && stackchan_camera_stuck());
    assert(!strcmp(order, "NSRn") && live_allocs == 0 && inits == 1 && opens == 0);
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_INVALID_RESPONSE && starts == 0);
    assert(inits == 1);
    puts("ok");
    return 0;
}

/* No sensor answering at the first capture: esp_video starts without a device; "no camera sensor found", back in
 * reset, the notice gone, nothing kept off; the next capture asks again, without a second start. Its own run: the
 * sensor is found, or not, at esp_video's one start. */
static int no_sensor(void)
{
    stackchan_camera_register();
    camera_frame_t f;
    sensor = false;
    for (int i = 0; i < 2; i++) {
        reset_marks();
        assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_FOUND && !strcmp(order, "NSRn"));
        assert(resets_low == 1 && encodes == 0 && live_allocs == 0 && inits == 1 && !stackchan_camera_stuck());
        assert_idle();
    }
    assert(!strcmp(stackchan_camera_error(ESP_ERR_NOT_FOUND), "no camera sensor found"));
    puts("ok");
    return 0;
}

/* The AW9523's handle that can't be added, at the first capture: out of memory, the line never raised, so the
 * notice goes and nothing is kept off; the next capture adds it. Its own run, as the handle is kept. */
/* The reset line already high (P1_0 read high, a write the camera didn't make): taken for raised, so the teardown
 * puts it low; one that then won't go low keeps the notice up and the camera off. Its own run, as that lasts. */
static int high_latch(void)
{
    stackchan_camera_register();
    camera_frame_t f;
    latch_preset = true;
    aw_p1 |= 1;
    sensor_running = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && !(aw_p1 & 1) && resets_low == 1);
    assert(!stackchan_camera_stuck() && !notice_up);
    camera_release(&f);
    reset_marks();
    aw_p1 |= 1;
    sensor_running = true;
    reset_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && notice_up && stackchan_camera_stuck());
    camera_release(&f);
    puts("ok");
    return 0;
}

static int aw_add_failing(void)
{
    stackchan_camera_register();
    camera_frame_t f;
    aw_add_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NO_MEM && starts == 0);
    assert(!strcmp(order, "Nn") && !notice_up && !stackchan_camera_stuck() && live_allocs == 0);
    aw_add_fails = false;
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && aw_adds == 1);
    camera_release(&f);
    puts("ok");
    return 0;
}

/* The sensor's SCCB device that can't be added, on a first capture: no stream, the camera torn down; the next
 * capture adds it and keeps it. */
static int sccb_add_failing(void)
{
    stackchan_camera_register();
    camera_frame_t f;
    sccb_add_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_FAIL && streamons == 0 && sccb_adds == 1 && sccb_devs == 0);
    assert(live_allocs == 0);
    assert_idle();
    sccb_add_fails = false;
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && streamons == 1 && sccb_adds == 2 && sccb_devs == 1);
    camera_release(&f);
    puts("ok");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "off")) return powering_off();
    if (argc > 1 && !strcmp(argv[1], "sccb")) return sccb_add_failing();
    if (argc > 1 && !strcmp(argv[1], "video-init")) return video_init_failing();
    if (argc > 1 && !strcmp(argv[1], "streamoff")) return streamoff_failing();
    if (argc > 1 && !strcmp(argv[1], "no-sensor")) return no_sensor();
    if (argc > 1 && !strcmp(argv[1], "aw-add")) return aw_add_failing();
    if (argc > 1 && !strcmp(argv[1], "high-latch")) return high_latch();
    stackchan_camera_register();
    assert(camera_get() && camera_get()->max_width == W && camera_get()->max_height == H);
    assert(strstr(camera_get()->name, "GC0308"));

    /* 640x480: the notice first, then the sensor out of reset; the frame kept is the first after 1.5 s; the
     * camera off and in reset before the encoder runs; quality steps down from 100 until the JPEG fits 150 KB:
     * 100, 95 and 90 make 180,000, 171,000 and 162,000 bytes, 85 makes 153,000. */
    camera_frame_t f;
    int64_t t0 = now_us;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK);
    assert(!strcmp(order, "NSRn") && wakes == 1);   /* notice, power, teardown, reset, then the notice goes */
    (void)t0;
    assert(kept_at_us - stream_start_us >= 1500000 + FRAME_US && kept_at_us - stream_start_us <= 1500000 + FRAME_US * 3);
    assert(streamons == 1 && streamoffs == 1 && inits == 1);
    assert(encodes == 4 && last_quality == 85 && enc_w == W && enc_h == H && enc_aligned);
    assert(f.width == W && f.height == H && f.len == 153000 && f.jpeg[0] == 85 && f.jpeg[f.len - 1] == 85);
    assert(stackchan_camera_quality(&f) == 85);
    /* The encoder had the kept frame, as the sensor sent it. */
    int kept = frame_no - 1;
    assert(enc_copy[0] == (uint8_t)kept && enc_copy[1] == 0 && enc_copy[3] == (uint8_t)(kept * 7));
    assert_idle();

    /* While a photo is out, the camera is busy and isn't touched. */
    reset_marks();
    camera_frame_t g;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &g) == ESP_ERR_INVALID_STATE && starts == 0);
    assert(!strcmp(stackchan_camera_error(ESP_ERR_INVALID_STATE), "camera busy"));

    /* On screen: the frame halved fills the 320x240 panel, in bands, then shows 10 s (muse_ui hides it then, or
     * at a tap or a talk, and the face comes back). */
    assert(stackchan_camera_show(&f, stackchan_camera_epoch()));
    assert(drawn_rows == 240 && draws == 1 && dones == 1 && hide_after_ms == 10000);   /* whole, one rectangle */
    camera_release(&f);
    assert(live_allocs == 0);

    /* In a call the notice still shows, over the call's screens, but no photo is drawn: the call keeps them. */
    reset_marks();
    call_on = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && !strcmp(order, "NSRn"));
    assert(!stackchan_camera_show(&f, stackchan_camera_epoch()) && draws == 0 && hide_after_ms == -1);
    camera_release(&f);
    call_on = false;
    assert(live_allocs == 0);

    /* A failed draw (the whole photo, or nothing of it) shows nothing and sets no timer. */
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK);
    reset_marks();
    draw_fails = true;
    assert(!stackchan_camera_show(&f, stackchan_camera_epoch()) && hide_after_ms == -1 && dones == 0);
    draw_fails = false;
    camera_release(&f);
    assert(live_allocs == 0);


    /* 320x240: the frame halved, at the first quality that fits: 100 makes 70,000 bytes. */
    reset_marks();
    assert(stackchan_camera_take(320, 240, stackchan_camera_epoch(), &f) == ESP_OK);
    assert(encodes == 1 && last_quality == 100 && enc_w == 320 && enc_h == 240 && enc_aligned);
    assert(f.width == 320 && f.height == 240 && f.len == 70000);
    camera_release(&f);
    assert(live_allocs == 0);
    assert_idle();

    /* Over 150 KB even at quality 20: refused, everything freed, the camera free for the next. */
    reset_marks();
    quality_bytes_640 = 8000;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_INVALID_SIZE && !f.jpeg);
    assert(encodes == 17 && last_quality == 20 && live_allocs == 0);   /* 100 down to 20, 5 apart */
    assert(!strcmp(stackchan_camera_error(ESP_ERR_INVALID_SIZE), "photo over 150 KB even at low quality"));
    assert_idle();
    quality_bytes_640 = 1800;

    /* A sensor esp_video found whose device won't open: a failure, not "no sensor", and not one that keeps the
     * camera off (esp_video isn't started again: the next capture opens it). */
    reset_marks();
    open_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_FAIL && !strcmp(order, "NSRn"));
    open_fails = false;
    assert(live_allocs == 0 && !stackchan_camera_stuck());
    assert_idle();
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && inits == 1 && opens == 1);
    camera_release(&f);
    assert(live_allocs == 0);

    /* No memory for esp_video's frame buffers: a memory error, everything undone, the DMA heap logged. */
    reset_marks();
    reqbufs_nomem = true;
    heap_reads = 0;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NO_MEM && streamons == 0 && live_allocs == 0);
    assert(heap_reads == 3);   /* logged once, where it failed, before the teardown */
    assert(!strcmp(stackchan_camera_error(ESP_ERR_NO_MEM), "camera memory allocation failed"));
    assert_idle();
    reqbufs_nomem = false;

    /* Another format than 640x480 YUYV is refused before streaming. */
    reset_marks();
    pixfmt = V4L2_PIX_FMT_UYVY;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_SUPPORTED && streamons == 0 && live_allocs == 0);
    assert_idle();
    pixfmt = V4L2_PIX_FMT_YUYV;

    /* Only the two sizes. */
    reset_marks();
    assert(stackchan_camera_take(1280, 960, stackchan_camera_epoch(), &f) == ESP_ERR_INVALID_ARG && starts == 0);
    assert(stackchan_camera_take(320, 480, stackchan_camera_epoch(), &f) == ESP_ERR_INVALID_ARG && starts == 0);

    /* And the camera still works after all of that. */
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && f.len == 153000);
    camera_release(&f);
    assert(live_allocs == 0);
    assert_idle();

    /* A dark screen lights for the notice first; one that stays dark, or no UI to show the notice on: no photo,
     * nothing powered. */
    reset_marks();
    dark = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && !strcmp(order, "NSRn"));
    camera_release(&f);
    reset_marks();
    dark = stays_dark = true;
    int64_t before = now_us;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "Nn") && starts == 0);
    assert(now_us - before >= 1500000);   /* it waited for the screen to light */
    assert(!strcmp(stackchan_camera_error(ESP_ERR_NOT_ALLOWED),
                   "the screen couldn't show the camera notice, so no photo was taken"));
    dark = stays_dark = false;
    reset_marks();
    ui_ready = false;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && order[0] == 0 && starts == 0);
    ui_ready = true;
    reset_marks();
    display_busy = true;   /* the display's lock not had in the 1.5 s */
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && order[0] == 0 && starts == 0);
    display_busy = false;
    assert(live_allocs == 0);
    assert_idle();

    /* A head that never held still (its motion task never took the hold): no frame counts; by the limit, no photo,
     * the camera torn down, and it says why. */
    reset_marks();
    head_moving = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_FINISHED && !strcmp(order, "NSRn"));
    assert(encodes == 0 && streamoffs == 1 && live_allocs == 0 && !stackchan_camera_stuck());
    assert(!strcmp(stackchan_camera_error(ESP_ERR_NOT_FINISHED), "the head didn't stop, so no photo was taken"));
    head_moving = false;
    assert_idle();

    /* A head that never held still and a sensor that sent no whole frame: the camera's failure, not the head's. */
    reset_marks();
    head_moving = all_short = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_TIMEOUT && encodes == 0);
    head_moving = all_short = false;
    assert(live_allocs == 0);
    assert_idle();

    /* The hold taken only 2 s into the stream: the frame kept is one queued 1.5 s after that, for the last move. */
    reset_marks();
    head_still_after_us = 2000000;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK);
    assert(kept_at_us - stream_start_us >= 2000000 + 1500000);
    head_still_after_us = 0;
    camera_release(&f);
    assert(live_allocs == 0);
    assert_idle();

    /* Whole frames all along, the hold taken so late (3.25 s) that its settle can't end by the limit: the head's
     * failure, not "no frame". */
    reset_marks();
    head_still_after_us = 3250000;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_FINISHED && encodes == 0);
    head_still_after_us = 0;
    assert(live_allocs == 0);
    assert_idle();

    /* Whole frames past the sensor's settle with the head not yet still, then a dequeue that fails: the camera's
     * failure, not the head's. */
    reset_marks();
    head_moving = true;
    dqbuf_fail_at = 30;   /* about 1.9 s in (frame numbers start at each stream; 1.5 s is frame 24) */
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_TIMEOUT && encodes == 0);
    head_moving = false;
    dqbuf_fail_at = -1;
    assert(live_allocs == 0);
    assert_idle();

    /* Whole frames only before the sensor's settle, the head not yet still, then every one cut short: the camera's
     * failure (the head kept out nothing that could have counted). */
    reset_marks();
    head_moving = true;
    short_from = 20;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_TIMEOUT && encodes == 0);
    head_moving = false;
    short_from = -1;
    assert(live_allocs == 0);
    assert_idle();

    /* An owner change in the notice's head start: nothing powered (no supply, no high write), the notice down, the
     * head let go. */
    reset_marks();
    revoke_in_head_start = true;
    high_writes = 0;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "Nn"));
    assert(ldo_calls == 0 && high_writes == 0 && starts == 0 && !motion_held && preview_drops == 1);
    preview_drops = 0;
    assert(live_allocs == 0);
    assert_idle();

    /* Its frame confirmed only just past the 1.5 s (between a poll before it and one after): too late, no photo,
     * nothing powered. */
    reset_marks();
    show_cost_us = 7000;   /* the polls fall at 1,487 and 1,507 ms */
    notice_late_us = 1500000 - 7000 + 5000;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "Nn") && starts == 0);
    notice_late_us = show_cost_us = 0;
    assert(live_allocs == 0);
    assert_idle();

    /* A lit screen whose frame with the notice never reaches the panel: no photo, nothing powered. */
    reset_marks();
    notice_unseen = true;
    before = now_us;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "Nn") && starts == 0);
    assert(now_us - before >= 1500000);
    notice_unseen = false;
    assert(live_allocs == 0);
    assert_idle();

    /* The screen dark and lit again between two frames, or the notice lost after the frame is kept: no photo,
     * the camera torn down. */
    reset_marks();
    blink_at_frame = 5;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "NSRn") && encodes == 0);
    blink_at_frame = -1;
    assert(live_allocs == 0);
    assert_idle();
    reset_marks();
    lost_after_keep = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "NSRn") && encodes == 0);
    lost_after_keep = false;
    assert(live_allocs == 0);
    assert_idle();

    /* The screen put to sleep while the sensor settles: the capture stops there, the camera torn down. */
    reset_marks();
    dark_at_settle = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "NSRn") && encodes == 0);
    dark_at_settle = dark = false;
    assert(live_allocs == 0);
    assert_idle();

    /* The screen put to sleep in the notice's head start: the sensor never leaves reset. */
    reset_marks();
    sensor_dark_on_set = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && starts == 0 && !strcmp(order, "Nn"));
    sensor_dark_on_set = dark = false;
    assert(live_allocs == 0);
    assert_idle();

    /* An owner change: a take for the older owner powers nothing; one under way stops at its next frame, torn
     * down; a photo of theirs isn't shown, nor stays up if the change comes as it goes up. */
    reset_marks();
    uint32_t old = stackchan_camera_epoch();
    stackchan_camera_revoke();
    assert(preview_drops == 1);
    assert(stackchan_camera_take(W, H, old, &f) == ESP_ERR_NOT_ALLOWED && starts == 0 && !strcmp(order, "Nn"));
    assert(live_allocs == 0);
    assert_idle();
    reset_marks();
    revoke_at_frame = 5;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED
           && !strcmp(order, "NSRn") && encodes == 0);
    revoke_at_frame = -1;
    assert(live_allocs == 0);
    assert_idle();
    reset_marks();
    old = stackchan_camera_epoch();
    assert(stackchan_camera_take(W, H, old, &f) == ESP_OK);
    stackchan_camera_revoke();
    preview_drops = 0;
    assert(!stackchan_camera_show(&f, old) && draws == 0 && preview_drops == 0);
    camera_release(&f);
    reset_marks();
    old = stackchan_camera_epoch();
    assert(stackchan_camera_take(W, H, old, &f) == ESP_OK);
    revoke_in_preview = true;
    preview_drops = 0;
    assert(!stackchan_camera_show(&f, old) && draws == 1 && preview_drops == 2);   /* the revoke's, and its own */
    revoke_in_preview = false;
    camera_release(&f);
    assert(live_allocs == 0);
    assert_idle();

    /* A high write that lands but reports a failure: the latch decides, and the photo is taken. */
    reset_marks();
    high_lands_but_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && !strcmp(order, "NSRn"));
    high_lands_but_fails = false;
    camera_release(&f);
    assert_idle();

    /* One that never lands: no photo, the line still low, the notice gone. */
    reset_marks();
    high_ignored = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_FAIL && starts == 0 && !strcmp(order, "Nn"));
    high_ignored = false;
    assert(live_allocs == 0);
    assert_idle();

    /* The notice lost during a high attempt that didn't land: no next attempt, no photo, the line low, the notice
     * gone. */
    reset_marks();
    high_ignored = lost_at_high = true;
    high_writes = 0;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && high_writes == 1);
    assert(starts == 0 && !strcmp(order, "Nn"));
    high_ignored = lost_at_high = false;
    assert(live_allocs == 0);
    assert_idle();

    /* Lost as the line went back low after the frame was kept: no photo either. */
    reset_marks();
    lost_at_low = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_ALLOWED && !strcmp(order, "NSRn"));
    lost_at_low = false;
    assert(encodes == 0 && live_allocs == 0 && !stackchan_camera_stuck());
    assert_idle();

    /* The line's direction write timing out: a failure, not "no frame" (no stream ever started). */
    reset_marks();
    set_dir_err = ESP_ERR_TIMEOUT;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_FAIL && starts == 0 && !strcmp(order, "Nn"));
    set_dir_err = ESP_OK;
    assert_idle();

    /* The camera's supply that won't come on, on a bus that won't read either: the line was never raised, so it's
     * low as the last capture left it; the notice goes, nothing kept off. */
    reset_marks();
    pmu_fails = aw_reads_fail = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_FAIL && starts == 0);
    pmu_fails = aw_reads_fail = false;
    assert(!notice_up && !stackchan_camera_stuck() && live_allocs == 0);
    assert_idle();

    /* The camera's supply that won't come on: an error, the sensor never out of reset, the notice gone. */
    reset_marks();
    pmu_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_FAIL && starts == 0 && !strcmp(order, "Nn"));
    pmu_fails = false;
    assert(live_allocs == 0);
    assert_idle();

    /* A frame done before the settle but dequeued late: not the photo; the first in a buffer queued after it is. */
    reset_marks();
    late_at_frame = 1;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && frame_no - 1 == 3);
    assert(enc_copy[0] == 3);
    late_at_frame = -1;
    camera_release(&f);
    assert(live_allocs == 0);
    assert_idle();

    /* A frame the DMA cut short (its last byte still the marker) is dropped and the next whole one kept. */
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK);
    int kept_normally = frame_no - 1;
    camera_release(&f);
    reset_marks();
    short_frame = kept_normally;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && frame_no - 1 == kept_normally + 1);
    assert(enc_copy[0] == (uint8_t)(kept_normally + 1));   /* the encoder had the whole frame */
    camera_release(&f);
    short_frame = -1;
    assert(live_allocs == 0);
    assert_idle();

    /* The marker: each buffer's last byte, written through before every queueing, 0xFF and 0x00 in turn. */
    reset_marks();
    msyncs = 0;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK);
    camera_release(&f);
    assert(msyncs >= 4);
    /* Both buffers armed before the stream starts, then each again before it's queued again. */
    assert(msync_buf[0] == 0 && msync_buf[1] == 1 && !msync_streaming[0] && !msync_streaming[1]);
    assert(msync_streaming[2] == 1);
    for (int b = 0; b < 2; b++) {
        int last = -1;
        for (int i = 0; i < msyncs && i < 256; i++) {
            if (msync_buf[i] != b) continue;
            assert(msync_val[i] == 0x00 || msync_val[i] == 0xFF);
            assert(last < 0 || msync_val[i] != last);   /* alternates, per buffer */
            last = msync_val[i];
        }
        assert(last >= 0);
    }

    /* Every frame cut short: no whole frame by the limit, a timeout, everything undone. */
    reset_marks();
    all_short = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_TIMEOUT && encodes == 0 && !strcmp(order, "NSRn"));
    all_short = false;
    assert(live_allocs == 0);
    assert_idle();

    /* The half clock not taken: a register that reads back otherwise, a transfer that fails, a device that can't be
     * added (the "sccb" run). Each fails the capture before the stream starts, the camera torn down; the SCCB
     * device stays for the next. */
    /* { register ignored, its value ignored (-1: any), transfer failing } */
    int fails[][3] = { { 0x28, -1, -1 }, { 0xe7, -1, -1 }, { 0xd2, 0x10, -1 }, { 0xd2, 0x90, -1 }, { -1, -1, 0 },
                       { -1, -1, 5 } };
    for (size_t i = 0; i < sizeof(fails) / sizeof(fails[0]); i++) {
        reset_marks();
        sccb_ignores = fails[i][0];
        sccb_ignores_val = fails[i][1];
        sccb_transfers = 0;
        sccb_fail_at = fails[i][2];
        int ons = streamons;
        assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_FAIL && streamons == ons && encodes == 0);
        sccb_ignores = sccb_ignores_val = sccb_fail_at = -1;
        assert(live_allocs == 0);
        assert_idle();
    }
    /* The device is added once and kept (the first capture above added it); every capture sets the clock again, as
     * the table at open undoes it. */
    reset_marks();
    int adds = sccb_adds;
    assert(adds == 1 && sccb_devs == 1);
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && sccb_adds == adds && sccb_writes == 14);
    camera_release(&f);
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && sccb_adds == adds && sccb_writes == 14);
    camera_release(&f);

    /* The stream that won't start: a memory error, the head released, everything undone. */
    reset_marks();
    streamon_fails = true;
    int held_before = holds;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NO_MEM && holds == held_before + 1 && !motion_held);
    streamon_fails = false;
    assert(live_allocs == 0);
    assert_idle();

    /* A buffer with less room than a frame: refused before any marker is written, the camera torn down. */
    reset_marks();
    small_buffer = true;
    msyncs = 0;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_NOT_SUPPORTED && msyncs == 0 && streamons == 0);
    small_buffer = false;
    assert(live_allocs == 0);
    assert_idle();

    /* Last, as it lasts until a restart: a reset line that won't go low keeps the notice up and the camera off. */
    reset_marks();
    reset_fails = true;
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_OK && notice_up && !strchr(order, 'n'));
    camera_release(&f);
    reset_marks();
    assert(stackchan_camera_take(W, H, stackchan_camera_epoch(), &f) == ESP_ERR_INVALID_RESPONSE && starts == 0 && wakes == 0);
    assert(!strcmp(stackchan_camera_error(ESP_ERR_INVALID_RESPONSE), "camera stuck: restart the device"));
    assert(live_allocs == 0);
    puts("ok");
    return 0;
}
