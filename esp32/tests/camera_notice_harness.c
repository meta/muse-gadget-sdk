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

/* muse_ui.c's camera notice (its state, on_notice_frame, and muse_ui_camera_notice_show/shown/lost/hide with the
 * frame tick's camera_notice_tick, copied as they are by test_camera_preview.py into camera_notice.inc), driven
 * by the display's own events: it counts as shown only once a frame with it has reached the panel with the screen
 * lit; a screen dark before it was asked for, or awake but not lit yet, never counts, however many frames LVGL
 * sends; a transfer given up asks again; a loss (the screen going dark, video) lasts until the next show; and a
 * hide that couldn't take the display lock is done at the next frame tick. */
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define CONFIG_MUSE_STACKCHAN_CAMERA 1
#define CONFIG_MUSE_LATEST_REPLY 0
#define CONFIG_MUSE_APP_VIEW 0
#define LV_OPA_COVER 255
#define LV_OBJ_FLAG_HIDDEN 1

typedef enum { LV_EVENT_RENDER_READY = 1, LV_EVENT_REFR_READY, LV_EVENT_FLUSH_WAIT_FINISH } lv_event_code_t;
typedef struct { lv_event_code_t code; } lv_event_t;
typedef struct { int unused; } lv_obj_t;

static lv_event_code_t lv_event_get_code(lv_event_t *e) { return e->code; }

static lv_obj_t notice_obj;
static lv_obj_t *s_camera_notice = &notice_obj;
static bool s_ready = true, hidden = true;
static int invalidates;
static void lv_obj_invalidate(lv_obj_t *o) { assert(o == &notice_obj); invalidates++; }
static void lv_obj_move_foreground(lv_obj_t *o) { assert(o == &notice_obj); }
static void lv_obj_set_hidden(lv_obj_t *o, bool h) { assert(o == &notice_obj); hidden = h; }

/* update_sleep's state (the LVGL task's): dark, and the brightness it last applied; the rest of what it touches. */
static bool s_dark;
static int s_brightness = 60;
static int64_t now_us;
static int64_t esp_timer_get_time(void) { return now_us; }
static bool asleep_state;
static bool muse_state_asleep(void) { return asleep_state; }
static bool s_home;
static bool passcode_busy(void) { return false; }
static void muse_passcode_screen_off(bool busy) { (void)busy; }
static void muse_passcode_ui_screen_off(void) {}
static void muse_passcode_screen_on(void) {}
static void muse_menu_close(void) {}
static lv_obj_t cover_obj, *s_cover = &cover_obj;
static int cover_opa;
static void lv_obj_set_style_bg_opa(lv_obj_t *o, int opa, int sel) { (void)o; (void)sel; cover_opa = opa; }
static int lv_obj_get_style_bg_opa(lv_obj_t *o, int part) { (void)o; (void)part; return cover_opa; }
static void lv_obj_remove_flag(lv_obj_t *o, int f) { (void)o; (void)f; }
static void lv_obj_add_flag(lv_obj_t *o, int f) { (void)o; (void)f; }
static void drop_held_touch(void) {}
static void prompt_hidden(void) {}
static int muse_settings_brightness(void) { return 60; }
static int s_preview_brightness = -1;
static bool muse_ui_camera_notice_shown(void);

static uint32_t faults;   /* muse_display_faults(): transfers the display gave up */
static uint32_t muse_display_faults(void) { return faults; }

static bool lock_free = true, locked;
static bool display_lock(int ms) { (void)ms; if (!lock_free) return false; locked = true; return true; }
static void display_unlock(void) { assert(locked); locked = false; }
/* The board's backlight: a write that fails (a BSP returning its errors) leaves it as it was. */
static bool backlight_fails, light_on = true;
static int light_writes, darkened_shown = -1;
static void set_brightness(int pct)
{
    light_writes++;
    if (!pct) darkened_shown = muse_ui_camera_notice_shown();   /* the notice, as the light goes */
    if (!backlight_fails) light_on = pct > 0;
}
static bool backlight_on(void) { return light_on && !backlight_fails; }
static const struct {
    bool (*display_lock)(int);
    void (*display_unlock)(void);
    void (*set_brightness)(int);
    bool (*backlight_on)(void);
    void (*panel_sleep)(bool);
} board = { display_lock, display_unlock, set_brightness, backlight_on, NULL };
static const __typeof__(board) *muse_board = &board;

#include "camera_notice.inc"

static void event(lv_event_code_t code)
{
    lv_event_t e = { code };
    on_notice_frame(&e);
}

/* One frame with it: rendered, the refresh done, the next refresh's transfers waited for, that refresh done. */
static void frame(void)
{
    event(LV_EVENT_RENDER_READY);
    event(LV_EVENT_REFR_READY);
    event(LV_EVENT_RENDER_READY);
    event(LV_EVENT_FLUSH_WAIT_FINISH);
    event(LV_EVENT_REFR_READY);
}

/* update_sleep's step into the dark, as it does it: dark, then the notice lost. */
static void goes_dark(void)
{
    s_dark = true;
    s_brightness = 0;
    muse_ui_camera_notice_lost();
}

int main(void)
{
    /* Lit: shown once its frame is on the panel, not before. */
    assert(muse_ui_camera_notice_show(1500) && !hidden && !locked && invalidates == 1);
    event(LV_EVENT_RENDER_READY);
    event(LV_EVENT_REFR_READY);
    assert(!muse_ui_camera_notice_shown() && invalidates == 2);   /* the next refresh asked for */
    event(LV_EVENT_FLUSH_WAIT_FINISH);
    assert(!muse_ui_camera_notice_shown());
    event(LV_EVENT_REFR_READY);
    assert(muse_ui_camera_notice_shown());
    muse_ui_camera_notice_hide();
    assert(hidden && !muse_ui_camera_notice_shown());

    /* Dark before it was asked for (asleep, LVGL still drawing): never shown, however many frames go, each asked
     * for again; lit, the next frame shows it. */
    goes_dark();
    assert(muse_ui_camera_notice_show(1500));
    for (int i = 0; i < 5; i++) {
        int before = invalidates;
        frame();
        assert(!muse_ui_camera_notice_shown() && invalidates == before + 2);
    }
    s_dark = false;
    s_brightness = 60;
    frame();
    assert(muse_ui_camera_notice_shown());
    muse_ui_camera_notice_hide();

    /* Awake but not lit yet (a wake whose brightness isn't on), or a wake a sleep took back: not shown. */
    s_brightness = 0;
    assert(muse_ui_camera_notice_show(1500));
    frame();
    frame();
    assert(!muse_ui_camera_notice_shown());
    s_dark = true;
    frame();
    assert(!muse_ui_camera_notice_shown());
    s_dark = false;
    s_brightness = 60;
    frame();
    assert(muse_ui_camera_notice_shown());
    muse_ui_camera_notice_hide();

    /* Woken from dark with a backlight write that fails (update_sleep's apply_brightness each tick): not shown however
     * many frames go, the write tried again every 500 ms; once it takes, shown. */
    goes_dark();
    light_on = false;
    s_dark = false;
    backlight_fails = true;
    assert(muse_ui_camera_notice_show(1500));
    light_writes = 0;
    for (int i = 0; i < 25; i++) {   /* a second of frame ticks (40 ms): again only every 500 ms */
        apply_brightness(60);
        frame();
        assert(!muse_ui_camera_notice_shown());
        now_us += 40000;
    }
    assert(light_writes == 2 && s_brightness == 60);
    backlight_fails = false;
    now_us += 500000;
    apply_brightness(60);
    frame();
    assert(muse_ui_camera_notice_shown() && light_writes == 3);
    now_us += 500000;
    apply_brightness(60);
    assert(light_writes == 3);   /* taken: not written again */
    muse_ui_camera_notice_hide();

    /* The screen going to sleep (update_sleep) with the notice shown: lost before the light goes, and not shown
     * again when it wakes. */
    s_dark = false;
    s_brightness = 60;
    light_on = true;
    assert(muse_ui_camera_notice_show(1500));
    frame();
    assert(muse_ui_camera_notice_shown());
    asleep_state = true;
    darkened_shown = -1;
    assert(update_sleep());
    assert(darkened_shown == 0 && s_dark && s_brightness == 0);
    asleep_state = false;
    assert(!update_sleep());
    frame();
    assert(!muse_ui_camera_notice_shown() && s_brightness == 60);
    muse_ui_camera_notice_hide();

    /* A transfer given up while its frame went: asked for again, shown by the next. */
    assert(muse_ui_camera_notice_show(1500));
    event(LV_EVENT_RENDER_READY);
    event(LV_EVENT_REFR_READY);
    faults++;
    event(LV_EVENT_FLUSH_WAIT_FINISH);
    event(LV_EVENT_REFR_READY);
    assert(!muse_ui_camera_notice_shown());
    frame();
    assert(muse_ui_camera_notice_shown());

    /* Lost once shown (the screen dark, or video): for good, whatever frames come, until the next show. */
    goes_dark();
    assert(!muse_ui_camera_notice_shown());
    s_dark = false;
    s_brightness = 60;
    frame();
    assert(!muse_ui_camera_notice_shown());
    muse_ui_camera_notice_hide();

    /* Lost before its frame was through: never shown. */
    assert(muse_ui_camera_notice_show(1500));
    event(LV_EVENT_RENDER_READY);
    muse_ui_camera_notice_lost();
    frame();
    assert(!muse_ui_camera_notice_shown());
    muse_ui_camera_notice_hide();

    /* A hide without the display lock: not shown from then, hidden at the next frame tick; a show clears it. */
    assert(muse_ui_camera_notice_show(1500));
    frame();
    assert(muse_ui_camera_notice_shown());
    lock_free = false;
    muse_ui_camera_notice_hide();
    assert(!muse_ui_camera_notice_shown() && !hidden);
    assert(!muse_ui_camera_notice_show(1500));   /* nor shown again without the lock */
    camera_notice_tick();
    assert(hidden);
    lock_free = true;
    camera_notice_tick();
    assert(muse_ui_camera_notice_show(1500) && !hidden);
    camera_notice_tick();   /* nothing owed any more */
    assert(!hidden);
    muse_ui_camera_notice_hide();
    assert(hidden);

    /* No UI, or no time to wait: no notice. */
    s_ready = false;
    assert(!muse_ui_camera_notice_show(1500));
    s_ready = true;
    assert(!muse_ui_camera_notice_show(0));
    puts("ok");
    return 0;
}
