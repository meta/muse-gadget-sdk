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

/* muse_ui.c's picture (image_hide_locked, image_drop_locked, image_sync,
 * muse_ui_image_draw, the camera preview's two functions,
 * muse_ui_image_hide_after and muse_ui_image_hide, copied as they are by
 * test_camera_preview.py into camera_preview.inc) for the Stack-Chan camera's
 * preview: it goes on a black screen with its 10 s; the first rectangle
 * anything else draws (display.*, a session's image) wipes all of it first
 * and cancels its time, so nothing of the photo stays under or beside the new
 * picture, which then keeps its own rules; that drawer's later rectangles are
 * its own; a timer set or cancelled ahead of a picture still to come leaves
 * the preview its time; an app or a video taking the screen takes the preview down and leaves
 * another picture alone; and a replacement that lands just before the expiry
 * or the take-down is never what goes. */
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_MUSE_STACKCHAN_CAMERA 1
#define CONFIG_MUSE_WATCHER_CAMERA 0
#define CONFIG_MUSE_GADGET_BLE_LIVE_CALL 0
#define CONFIG_MUSE_APP_VIEW 1
#define CONFIG_MUSE_VIDEO 1

#define W 320
#define H 240
#define PHOTO 0xF81F   /* the photo's pixels: a value nothing else here draws */
#define MALLOC_CAP_SPIRAM 1
#define portMAX_DELAY 0xffffffffu
#define LV_OBJ_FLAG_HIDDEN 1
#define LV_IMAGE_HEADER_MAGIC 0x19
#define LV_COLOR_FORMAT_RGB565 0x12
#define LV_MIN(a, b) ((a) < (b) ? (a) : (b))
#define LV_MAX(a, b) ((a) > (b) ? (a) : (b))
#define ESP_LOGI(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)

typedef void *TaskHandle_t;
typedef int *SemaphoreHandle_t;
typedef struct { int x1, y1, x2, y2; } lv_area_t;
typedef struct { int unused; } lv_obj_t;

/* Two tasks, by name: the camera's worker and the one fetching Muse's picture. */
static int camera_task, muse_task;
static TaskHandle_t s_current = &muse_task;

static TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return s_current;
}

/* The image's lock. before_take: another task's draw that gets the lock first, just before the next taker. */
static int s_mutex_held;
static void (*before_take)(void);
static int xSemaphoreTake(SemaphoreHandle_t s, unsigned t)
{
    (void)t;
    if (before_take) {
        void (*run)(void) = before_take;
        before_take = NULL;
        run();
    }
    assert(!*s);
    *s = 1;
    return 1;
}
static int xSemaphoreGive(SemaphoreHandle_t s)
{
    assert(*s);
    *s = 0;
    return 1;
}

static int64_t now_us = 1000000;
static int64_t esp_timer_get_time(void)
{
    return now_us;
}

static int live;
static void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    assert(caps == MALLOC_CAP_SPIRAM);
    live++;
    return calloc(n, size);
}
static void heap_caps_free(void *p)
{
    live--;
    free(p);
}

/* The LVGL object, as far as the picture goes. */
static bool hidden = true, asleep = true;
static const void *shown_src;
static lv_area_t invalidated;
static int invalidations;
static void lv_obj_add_flag(lv_obj_t *o, int f)
{
    (void)o;
    assert(f == LV_OBJ_FLAG_HIDDEN);
    hidden = true;
}
static void lv_obj_remove_flag(lv_obj_t *o, int f)
{
    (void)o;
    assert(f == LV_OBJ_FLAG_HIDDEN);
    hidden = false;
}
static bool lv_obj_has_flag(lv_obj_t *o, int f)
{
    (void)o;
    assert(f == LV_OBJ_FLAG_HIDDEN);
    return hidden;
}
static void lv_obj_set_hidden(lv_obj_t *o, bool on)
{
    (void)o;
    hidden = on;
}
static void lv_obj_set_flag(lv_obj_t *o, int f, bool on)
{
    (void)o;
    assert(f == LV_OBJ_FLAG_HIDDEN);
    hidden = on;
}
static void lv_image_set_src(lv_obj_t *o, const void *src)
{
    (void)o;
    shown_src = src;
}
static void lv_obj_invalidate_area(lv_obj_t *o, const lv_area_t *a)
{
    (void)o;
    invalidated = *a;
    invalidations++;
}
static void muse_state_set_asleep(bool on)
{
    asleep = on;
}
static void muse_menu_close(void) {}
static bool locked_face;
static bool muse_passcode_ui_locked_face(void)
{
    return locked_face;
}

/* Who else has the screen: a voice call, an app. */
static bool in_call, app_open;
static bool muse_voice_in_call(void)
{
    return in_call;
}
static bool video_open;
static bool muse_video_is_open(void)
{
    return video_open;
}
static bool muse_app_view_is_open(void)
{
    return app_open;
}

static int locks;
static bool display_busy;   /* held elsewhere past any bounded wait */
static bool display_lock(int ms)
{
    if (display_busy) {
        assert(ms >= 0);   /* only a bounded wait finds it busy */
        return false;
    }
    locks++;
    return true;
}
static void display_unlock(void)
{
    locks--;
}
static const struct { bool (*display_lock)(int); void (*display_unlock)(void); } board = { display_lock,
                                                                                            display_unlock };
static const __typeof__(board) *muse_board = &board;

/* muse_ui.c's statics for the picture. */
static bool s_ready = true;
static int s_w = W, s_h = H;
static lv_obj_t s_image_obj, *s_image = &s_image_obj;
static SemaphoreHandle_t s_image_mutex = &s_mutex_held;
static uint16_t *s_image_buf;
static struct {
    struct { int magic, cf, w, h, stride; } header;
    size_t data_size;
    const uint8_t *data;
} s_image_dsc;
static atomic_uint s_image_hide_ms;
static lv_area_t s_image_area;
static bool s_image_dirty;
static bool s_image_preview;
static _Atomic(TaskHandle_t) s_preview_task;
static int s_preview_ms;
static atomic_uint s_preview_gen, s_preview_drop;
static bool (*s_preview_current)(uint32_t token);
static uint32_t s_preview_token;
#define PREVIEW_LOCK_MS 1000

/* The camera's owner: the preview's current(token). */
static uint32_t owner = 1;
static bool owner_is(uint32_t token)
{
    return token == owner;
}

static void muse_ui_image_hide(void);   /* muse_ui.h's, made static here with the rest */
#include "camera_preview.inc"

static uint16_t px[W * H];

/* w x h of v, high byte first as muse_ui_image_draw takes them. */
static const uint16_t *fill(int w, int h, uint16_t v)
{
    for (int i = 0; i < w * h; i++) px[i] = (uint16_t)((v & 0xFF) << 8 | v >> 8);
    return px;
}

static int count(uint16_t v)
{
    int n = 0;
    for (int i = 0; s_image_buf && i < W * H; i++) n += s_image_buf[i] == v;
    return n;
}

/* A frame on the LVGL task: the display lock held, as muse_ui's tick holds it. */
static void frame(void)
{
    display_lock(-1);
    image_sync();
    display_unlock();
}

/* The photo, up for 10 s: no other call sets its time. */
static void preview(void)
{
    s_current = &camera_task;
    assert(muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner));
    s_current = &muse_task;
    assert(atomic_load(&s_image_hide_ms) != 0 && s_image_preview && count(PHOTO) == W * H);
    frame();   /* shown, its area drawn */
    assert(!hidden && shown_src && !s_image_dirty);
}

/* Muse's picture starts: a band of a small JPEG, centred (display.draw_file, draw_url, a session's image). */
static void muse_draws(void)
{
    assert(muse_ui_image_draw(80, 60, 160, 16, fill(160, 16, 0x1234)));
}

int main(void)
{
    /* The photo comes down at its 10 s, by itself. */
    preview();
    now_us += 9 * 1000000LL;
    frame();
    assert(!hidden && s_image_buf);
    now_us += 1000000;
    frame();
    assert(hidden && !s_image_buf && !s_image_preview && live == 0);

    /* Muse draws while it shows: the photo goes, all of it, before that first rectangle; its time with it; the rest
     * of the screen is black, and the whole screen is drawn again. */
    preview();
    muse_draws();
    assert(atomic_load(&s_image_hide_ms) == 0 && !s_image_preview);
    assert(count(PHOTO) == 0 && count(0x1234) == 160 * 16 && count(0) == W * H - 160 * 16);
    invalidations = 0;
    frame();
    assert(invalidations == 1 && invalidated.x1 == 0 && invalidated.y1 == 0 && invalidated.x2 == W - 1
           && invalidated.y2 == H - 1);
    /* Its next band is its own: nothing of the first goes. */
    assert(muse_ui_image_draw(80, 76, 160, 16, fill(160, 16, 0x5678)));
    assert(count(0x1234) == 160 * 16 && count(0x5678) == 160 * 16 && count(PHOTO) == 0);
    /* Past the photo's 10 s Muse's picture is still up: it keeps its own rules (up until a tap). */
    now_us += 11 * 1000000LL;
    frame();
    assert(!hidden && count(0x1234) == 160 * 16);

    /* A photo after a picture of Muse's: on a black screen, none of the old picture beside it. */
    s_current = &camera_task;
    assert(muse_ui_image_preview(40, 30, 240, 180, fill(240, 180, PHOTO), 10000, owner_is, owner));
    s_current = &muse_task;
    assert(count(0x1234) == 0 && count(0x5678) == 0 && count(PHOTO) == 240 * 180 && s_image_preview);
    /* A single row drawn over it (display.draw_file's smallest): the photo still goes, all of it. */
    assert(muse_ui_image_draw(0, 0, W, 1, fill(W, 1, 0x0F0F)));
    assert(count(PHOTO) == 0 && count(0x0F0F) == W && atomic_load(&s_image_hide_ms) == 0);
    muse_ui_image_hide();
    assert(live == 0);

    /* A session's image cancels a timer before its picture comes (session_image.c): the photo keeps its 10 s
     * until the picture's first rectangle, and goes at them if none comes. */
    preview();
    muse_ui_image_hide_after(0);
    assert(atomic_load(&s_image_hide_ms) != 0);
    now_us += 10 * 1000000LL;
    frame();
    assert(hidden && !s_image_buf && live == 0);

    /* A session's image that comes empty (no rectangle) still sets its own time on screen: not the photo's. */
    preview();
    unsigned own = atomic_load(&s_image_hide_ms);
    muse_ui_image_hide_after(60000);
    assert(atomic_load(&s_image_hide_ms) == own);
    now_us += 10 * 1000000LL;
    frame();
    assert(hidden && !s_image_buf && live == 0);

    /* Before the UI is up (no lock yet): a timer set or cancelled as before, the lock untouched. */
    s_ready = false;
    s_image_mutex = NULL;
    muse_ui_image_hide_after(5000);
    assert(atomic_load(&s_image_hide_ms) != 0);
    muse_ui_image_hide_after(0);
    assert(atomic_load(&s_image_hide_ms) == 0);
    s_image_mutex = &s_mutex_held;
    s_ready = true;

    /* Muse's draw lands just before the photo's expiry takes the lock: Muse's picture stays. */
    preview();
    now_us += 10 * 1000000LL;
    before_take = muse_draws;
    frame();
    assert(!hidden && s_image_buf && count(PHOTO) == 0 && count(0x1234) == 160 * 16);
    muse_ui_image_hide();

    /* An app opening (muse_app_view_open) or a video (muse_video.c): the preview comes down... */
    preview();
    muse_ui_image_preview_end();
    assert(!s_image_buf && hidden && !s_image_preview && live == 0 && locks == 0);
    /* ... another picture stays for its own rules, */
    muse_draws();
    muse_ui_image_preview_end();
    assert(s_image_buf && count(0x1234) == 160 * 16);
    muse_ui_image_hide();
    /* ... and so does one that replaced the preview just before the take-down took the lock. */
    preview();
    before_take = muse_draws;
    muse_ui_image_preview_end();
    assert(s_image_buf && count(PHOTO) == 0 && count(0x1234) == 160 * 16 && locks == 0);
    muse_ui_image_hide();

    /* A hide (a tap) ends the preview: the next picture starts fresh, nothing to wipe, its own timer kept. */
    preview();
    muse_ui_image_hide();
    assert(!s_image_preview && !s_image_buf);
    assert(muse_ui_image_draw(0, 0, 8, 8, fill(8, 8, 0x2222)) && count(0x2222) == 64 && count(0) == W * H - 64);
    muse_ui_image_hide_after(5000);   /* display.show_image's */
    assert(atomic_load(&s_image_hide_ms) != 0);
    muse_ui_image_hide_after(0);      /* a cancel, for a picture not the camera's: as before */
    assert(atomic_load(&s_image_hide_ms) == 0);
    muse_ui_image_hide();
    assert(live == 0 && locks == 0 && !s_mutex_held);

    /* An app or a voice call has the screen: no preview goes up under it, nothing drawn, no time set. */
    s_current = &camera_task;
    app_open = true;
    assert(!muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner) && !s_image_buf && locks == 0);
    app_open = false;
    in_call = true;
    assert(!muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner) && !s_image_buf);
    in_call = false;
    video_open = true;   /* and a clip's view: the photo doesn't surface after it */
    assert(!muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner) && !s_image_buf);
    video_open = false;
    s_current = &muse_task;
    assert(atomic_load(&s_image_hide_ms) == 0 && live == 0);
    /* A call that starts once it's drawn, shown yet or not: it comes down at the next frame. */
    s_current = &camera_task;
    assert(muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner));
    s_current = &muse_task;
    in_call = true;
    frame();
    assert(!s_image_buf && hidden && !shown_src && live == 0);
    in_call = false;
    preview();
    in_call = true;
    frame();
    assert(!s_image_buf && hidden && live == 0);
    in_call = false;
    preview();
    video_open = true;
    frame();
    assert(!s_image_buf && hidden && live == 0);
    video_open = false;

    /* An owner change (muse_ui_image_preview_drop): the preview up then comes down at the next frame; the next
     * one, the new owner's, stays. */
    preview();
    muse_ui_image_preview_drop();
    frame();
    assert(!s_image_buf && hidden && live == 0);
    preview();
    frame();
    assert(!hidden && s_image_preview);
    muse_ui_image_hide();

    /* The camera's owner changing after the preview went up: it comes down at the next frame, before it's drawn
     * again, without a drop. One whose owner changed before it went up (while it waited for the display) isn't
     * drawn, and a picture up meanwhile stays. */
    preview();
    owner++;
    frame();
    assert(!s_image_buf && hidden && live == 0);
    muse_draws();
    s_current = &camera_task;
    assert(!muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner - 1));
    s_current = &muse_task;
    assert(!s_image_preview && count(PHOTO) == 0 && s_image_buf);
    muse_ui_image_hide();
    frame();

    /* The display not had within its wait (held elsewhere): no preview, nothing drawn. */
    display_busy = true;
    s_current = &camera_task;
    assert(!muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner) && !s_image_buf);
    s_current = &muse_task;
    display_busy = false;

    /* A download that failed after a preview went up leaves the preview; one whose own picture is up takes it. */
    preview();
    muse_ui_image_abandon();
    assert(s_image_preview && count(PHOTO) == W * H && !hidden);
    muse_draws();
    muse_ui_image_abandon();
    assert(!s_image_buf && hidden && live == 0 && locks == 0);

    /* The face locked (the passcode's): the photo isn't shown on it, keeps its time, shows once unlocked. */
    locked_face = true;
    s_current = &camera_task;
    assert(muse_ui_image_preview(0, 0, W, H, fill(W, H, PHOTO), 10000, owner_is, owner));
    s_current = &muse_task;
    frame();
    assert(hidden && s_image_preview);
    locked_face = false;
    frame();
    assert(!hidden);
    now_us += 10 * 1000000LL;
    frame();
    assert(!s_image_buf && hidden && live == 0 && locks == 0 && !s_mutex_held);
    puts("ok");
    return 0;
}
