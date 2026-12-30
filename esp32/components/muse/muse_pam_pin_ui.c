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
 * Wave Charm manual PIN lock screen (CONFIG_MUSE_PAM_PIN_LOCK).
 *
 * Implements the muse_passcode_ui.h contract in logical 466x466 coordinates
 * (central display/touch rotation handles panel orientation):
 *   - 100 px circular avatar at centre (233, 62) with lavender ring
 *   - 4 PIN dots at centre y=130 (filled lavender / hollow / red on error)
 *   - Edge-to-edge calculator keypad (muse_pam_keypad.h), 4 equal 68 px rows, 5 px gutters:
 *       rows 1-2-3 / 4-5-6 / 7-8-9 at y=164 / 237 / 310 (ends y=378)
 *       bottom row (blank | 0 | red backspace) at y=383..451, labels vertically centred (y=417)
 *       15 px black bezel margin below y=451
 *   - Wait countdown overlay after 5 wrong tries + honest Forgot PIN screen
 *     leading to existing reset-pairing path only
 *
 * Security: never prints or logs entered digits, salt, or hash.
 */

#include "muse_passcode_ui.h"

#include "sdkconfig.h"

#if defined(CONFIG_MUSE_PAM_PIN_LOCK) && CONFIG_MUSE_PAM_PIN_LOCK

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "muse_icons.h"
#include "muse_link.h"
#include "muse_pam_keypad.h"
#include "muse_passcode.h"
#include "muse_settings_ui.h"
#include "muse_ui.h"
#if defined(CONFIG_MUSE_AVATAR_SYNC) && CONFIG_MUSE_AVATAR_SYNC
#include "muse_avatar.h"
#include "muse_avatar_render.h"
#endif

static const char *TAG = "pam_pin";

/* ---------- Geometry (466x466 logical, pure black, equal-height rows) ---------- */

#define PIN_SCREEN_W      466
#define PIN_SCREEN_H      466
#define PIN_CX            233

#define PIN_AV_PX         100
#define PIN_AV_CY         62
#define PIN_AV_X          (PIN_CX - PIN_AV_PX / 2)   /* 183 */
#define PIN_AV_Y          (PIN_AV_CY - PIN_AV_PX / 2) /* 12 -> bottom 112 */

#define PIN_DOT_D         14
#define PIN_DOT_PITCH     32
#define PIN_DOTS_W        (3 * PIN_DOT_PITCH + PIN_DOT_D) /* 110 */
#define PIN_DOTS_X        (PIN_CX - PIN_DOTS_W / 2)       /* 178 */
#define PIN_DOTS_CY       130
#define PIN_DOTS_Y        (PIN_DOTS_CY - PIN_DOT_D / 2)   /* 123 -> bottom 137 */

#define PIN_PROMPT_Y      141
#define PIN_PROMPT_H      18                              /* ends 159 */

#define PIN_KP_GAP        5
#define PIN_KP_TOP_Y      164
#define PIN_KP_ROW_H      68
#define PIN_KP_TOP_H      (3 * PIN_KP_ROW_H + 2 * PIN_KP_GAP) /* 214 -> ends y=378 */

#define PIN_KP_BOT_Y      (PIN_KP_TOP_Y + PIN_KP_TOP_H + PIN_KP_GAP) /* 383 */
#define PIN_KP_BOT_H      PIN_KP_ROW_H                               /* 68 -> ends y=451, 15 px black below */
#define PIN_KP_DEL_OFS_X  -38                                        /* cell centre 390 -> 352, glyph right 364.5 clears circle at every glyph row */

/* ---------- Palette ---------- */

#define PIN_COLOR_BG      0x000000u
#define PIN_COLOR_ACCENT  0xa78bfau /* lavender ring & filled dots */
#define PIN_COLOR_HOLLOW  0x5b5470u
#define PIN_COLOR_TEXT    0xf5f4fau
#define PIN_COLOR_DIM     0x968fafu
#define PIN_COLOR_DANGER  0xef4444u
#define PIN_COLOR_CARD    0x1c1c22u
#define PIN_COLOR_PRESSED 0x343440u

/* ---------- Timing (matches upstream muse_passcode_ui.c) ---------- */

#define T_SUBMIT_MS       120
#define T_RIGHT_MS        150
#define T_SHAKE_MS        400
#define T_DOTS_MS         600
#define T_PROMPT_MS       1500
#define T_RESET_ARM_MS    3000

typedef enum { S_NONE = 0, S_KEYPAD, S_WAIT, S_FORGOT } screen_t;
typedef enum {
    P_UNLOCK = 0,
    P_VERIFY_CHANGE,
    P_VERIFY_OFF,
    P_CHOOSE,
    P_CONFIRM,
} purpose_t;

static bool s_built;
static bool s_was_locked;
static bool s_flow;
static bool s_lock_after_setup;
static screen_t s_mode;
static purpose_t s_purpose;
static void (*s_done)(bool changed);

static lv_obj_t *s_screen;
static lv_obj_t *s_av_wrap;
static lv_obj_t *s_av_img;
static lv_obj_t *s_av_fallback;
static lv_obj_t *s_dots_box;
static lv_obj_t *s_dots[MUSE_PASS_DIGITS];
static lv_obj_t *s_prompt;
static lv_obj_t *s_kp_top;
static lv_obj_t *s_kp_bot;
static lv_obj_t *s_wait_box;
static lv_obj_t *s_wait_lbl;
static lv_obj_t *s_forgot_box;
static lv_obj_t *s_reset_lbl;

/* Static 100x100 RGB565 snapshot of the personal avatar while lock screen is visible. */
static uint16_t *s_av_buf;
static lv_image_dsc_t s_av_dsc;

static char s_entry[MUSE_PASS_DIGITS];
static char s_first[MUSE_PASS_DIGITS];
static int s_n;
static bool s_busy;
static bool s_red;
static bool s_submit_due;
static bool s_right_due;
static bool s_reset_armed;
static int s_wrong_phase;
static int s_wait_shown = -1;
static uint32_t s_t_submit;
static uint32_t s_t_right;
static uint32_t s_t_wrong;
static uint32_t s_t_reset;
static lv_timer_t *s_timer;

static void wipe(void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--) *b++ = 0;
}

static uint32_t now_ms(void) { return lv_tick_get(); }
static uint32_t since(uint32_t t) { return lv_tick_elaps(t); }

/* ---------- Avatar snapshot (19.5 KiB PSRAM, freed when unlocked) ---------- */

static void avatar_free(void)
{
    if (s_av_img) {
        lv_obj_add_flag(s_av_img, LV_OBJ_FLAG_HIDDEN);
        lv_image_set_src(s_av_img, NULL);
    }
    if (s_av_buf) {
        free(s_av_buf);
        s_av_buf = NULL;
    }
    if (s_av_fallback) {
        lv_obj_remove_flag(s_av_fallback, LV_OBJ_FLAG_HIDDEN);
    }
}

static void avatar_refresh(void)
{
#if defined(CONFIG_MUSE_AVATAR_SYNC) && CONFIG_MUSE_AVATAR_SYNC
    if (!s_av_img || !s_av_fallback) return;
    const muse_avatar_image_t *img = muse_avatar_acquire();
    if (!img || !img->data.pixels || img->data.width <= 0 || img->data.height <= 0) {
        if (img) muse_avatar_release(img);
        avatar_free();
        return;
    }
    if (!s_av_buf) {
        s_av_buf = heap_caps_malloc((size_t)PIN_AV_PX * PIN_AV_PX * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!s_av_buf) {
            muse_avatar_release(img);
            avatar_free();
            return;
        }
    }
    const uint8_t *alpha = NULL;
#if defined(CONFIG_MUSE_AVATAR_WHITE_MATTE) && CONFIG_MUSE_AVATAR_WHITE_MATTE
    alpha = muse_avatar_image_alpha(img);
#endif
    bool ok = muse_avatar_blit_alpha_cover(&img->data, alpha, PIN_AV_PX,
                                           MUSE_AVATAR_BILINEAR, 0x0000,
                                           s_av_buf, PIN_AV_PX,
                                           0, PIN_AV_PX - 1, 0, PIN_AV_PX - 1);
    muse_avatar_release(img);
    if (!ok) {
        avatar_free();
        return;
    }
    memset(&s_av_dsc, 0, sizeof(s_av_dsc));
    s_av_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_av_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_av_dsc.header.w = PIN_AV_PX;
    s_av_dsc.header.h = PIN_AV_PX;
    s_av_dsc.header.stride = PIN_AV_PX * sizeof(uint16_t);
    s_av_dsc.data_size = (uint32_t)(PIN_AV_PX * PIN_AV_PX * sizeof(uint16_t));
    s_av_dsc.data = (const uint8_t *)s_av_buf;
    lv_image_set_src(s_av_img, &s_av_dsc);
    lv_obj_remove_flag(s_av_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_av_fallback, LV_OBJ_FLAG_HIDDEN);
#else
    avatar_free();
#endif
}

/* ---------- Visual updates ---------- */

static const char *default_prompt(void)
{
    switch (s_purpose) {
    case P_VERIFY_CHANGE:
    case P_VERIFY_OFF:
        return "Current PIN";
    case P_CHOOSE:
        return s_lock_after_setup ? "Set PIN to lock" : "Set new PIN";
    case P_CONFIRM:
        return "Confirm PIN";
    case P_UNLOCK:
    default:
        return ""; /* clean unlock screen: avatar + dots + keypad only */
    }
}

static void set_prompt(const char *txt, uint32_t color)
{
    if (!s_prompt) return;
    lv_obj_set_style_text_color(s_prompt, lv_color_hex(color), 0);
    lv_label_set_text(s_prompt, txt ? txt : "");
}

static void paint_dots(void)
{
    for (int i = 0; i < MUSE_PASS_DIGITS; i++) {
        if (!s_dots[i]) continue;
        if (s_red) {
            lv_obj_set_style_bg_color(s_dots[i], lv_color_hex(PIN_COLOR_DANGER), 0);
            lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(s_dots[i], lv_color_hex(PIN_COLOR_DANGER), 0);
        } else if (i < s_n) {
            lv_obj_set_style_bg_color(s_dots[i], lv_color_hex(PIN_COLOR_ACCENT), 0);
            lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(s_dots[i], lv_color_hex(PIN_COLOR_ACCENT), 0);
        } else {
            lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_color(s_dots[i], lv_color_hex(PIN_COLOR_HOLLOW), 0);
        }
    }
}

static void clear_entry(void)
{
    wipe(s_entry, sizeof(s_entry));
    s_n = 0;
    s_busy = false;
    s_submit_due = false;
    paint_dots();
}

static void update_wait_text(void)
{
    if (!s_wait_lbl) return;
    int64_t left_ms = muse_passcode_wait_left_ms();
    int secs = (int)((left_ms + 999) / 1000);
    if (secs < 0) secs = 0;
    if (secs == s_wait_shown) return;
    s_wait_shown = secs;
    char buf[48];
    if (secs >= 60) {
        snprintf(buf, sizeof(buf), "Try again in %d:%02d", secs / 60, secs % 60);
    } else {
        snprintf(buf, sizeof(buf), "Try again in %ds", secs);
    }
    lv_label_set_text(s_wait_lbl, buf);
}

static void show_mode(screen_t mode)
{
    s_mode = mode;
    if (!s_screen) return;
    if (mode == S_NONE) {
        lv_obj_add_flag(s_screen, LV_OBJ_FLAG_HIDDEN);
        avatar_free();
        wipe(s_entry, sizeof(s_entry));
        wipe(s_first, sizeof(s_first));
        s_n = 0;
        s_busy = s_red = s_submit_due = s_right_due = s_reset_armed = false;
        s_wrong_phase = 0;
        return;
    }

    bool first_show = lv_obj_has_flag(s_screen, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_screen);
    if (first_show) {
        avatar_refresh();
    }

    bool keypad = (mode == S_KEYPAD);
    bool wait = (mode == S_WAIT);
    bool forgot = (mode == S_FORGOT);

    lv_obj_set_flag(s_dots_box, LV_OBJ_FLAG_HIDDEN, !keypad);
    lv_obj_set_flag(s_prompt, LV_OBJ_FLAG_HIDDEN, !keypad);
    lv_obj_set_flag(s_kp_top, LV_OBJ_FLAG_HIDDEN, !keypad);
    lv_obj_set_flag(s_kp_bot, LV_OBJ_FLAG_HIDDEN, !keypad);
    lv_obj_set_flag(s_wait_box, LV_OBJ_FLAG_HIDDEN, !wait);
    lv_obj_set_flag(s_forgot_box, LV_OBJ_FLAG_HIDDEN, !forgot);

    if (wait) {
        s_wait_shown = -1;
        update_wait_text();
    }
    if (forgot) {
        s_reset_armed = false;
        lv_label_set_text_static(s_reset_lbl, "Reset pairing");
    }
    if (keypad) {
        set_prompt(default_prompt(), s_purpose == P_UNLOCK ? PIN_COLOR_DIM : PIN_COLOR_ACCENT);
        paint_dots();
    }
}

static void finish_flow(bool changed)
{
    void (*done)(bool) = s_done;
    s_done = NULL;
    s_flow = false;
    s_lock_after_setup = false;
    wipe(s_first, sizeof(s_first));
    clear_entry();
    if (!muse_passcode_locked()) {
        show_mode(S_NONE);
    }
    if (done) {
        done(changed);
    }
}

static void start_wrong(const char *msg)
{
    s_red = true;
    s_busy = true;
    s_wrong_phase = 1;
    s_t_wrong = now_ms();
    paint_dots();
    set_prompt(msg, PIN_COLOR_DANGER);
}

static void submit_entry(void)
{
    if (s_purpose == P_CHOOSE) {
        memcpy(s_first, s_entry, MUSE_PASS_DIGITS);
        s_purpose = P_CONFIRM;
        clear_entry();
        set_prompt(default_prompt(), PIN_COLOR_ACCENT);
        return;
    }

    if (s_purpose == P_CONFIRM) {
        if (memcmp(s_first, s_entry, MUSE_PASS_DIGITS) != 0) {
            /* Mismatch restarts Set PIN flow from the beginning. */
            wipe(s_first, sizeof(s_first));
            s_purpose = P_CHOOSE;
            start_wrong("PINs didn't match");
            return;
        }
        bool lock_now = s_lock_after_setup;
        bool ok = muse_passcode_set(s_entry);
        wipe(s_first, sizeof(s_first));
        clear_entry();
        if (!ok) {
            s_purpose = P_CHOOSE;
            start_wrong("Couldn't save PIN");
            return;
        }
        if (lock_now) {
            s_flow = false;
            s_lock_after_setup = false;
            s_done = NULL;
            s_purpose = P_UNLOCK;
            muse_passcode_lock_now();
            s_was_locked = true;
            show_mode(S_KEYPAD);
            return;
        }
        finish_flow(true);
        return;
    }

    /* Unlock or verify current PIN. */
    muse_pass_result_t r = muse_passcode_check(s_entry);
    if (r == MUSE_PASS_WAITING) {
        clear_entry();
        show_mode(S_WAIT);
        return;
    }
    if (r == MUSE_PASS_WAIT) {
        clear_entry();
        show_mode(S_WAIT);
        return;
    }
    if (r == MUSE_PASS_WRONG) {
        start_wrong("Wrong PIN");
        return;
    }
    /* MUSE_PASS_RIGHT */
    clear_entry();
    if (s_purpose == P_VERIFY_CHANGE) {
        s_purpose = P_CHOOSE;
        set_prompt(default_prompt(), PIN_COLOR_ACCENT);
        return;
    }
    if (s_purpose == P_VERIFY_OFF) {
        muse_passcode_turn_off();
        finish_flow(true);
        return;
    }
    /* Unlock succeeded. */
    s_right_due = true;
    s_busy = true;
    s_t_right = now_ms();
}

static void on_digit(char d)
{
    if (s_mode != S_KEYPAD || s_busy || s_red) return;
    if (s_n >= MUSE_PASS_DIGITS) return;
    s_entry[s_n++] = d;
    paint_dots();
    if (s_n == MUSE_PASS_DIGITS) {
        s_busy = true;
        s_submit_due = true;
        s_t_submit = now_ms();
    }
}

static void on_backspace(void)
{
    if (s_mode != S_KEYPAD || s_busy || s_red) return;
    if (s_n > 0) {
        s_entry[--s_n] = 0;
        paint_dots();
        return;
    }
    /* Empty backspace cancels unlocked Settings / first-time Set PIN flows. */
    if (s_flow && !muse_passcode_locked()) {
        finish_flow(false);
    }
}

static void on_kp_top_key(lv_event_t *e)
{
    static const char TOP_DIGITS[9] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    uint32_t id = lv_buttonmatrix_get_selected_button(lv_event_get_target(e));
    if (id < 9u) {
        on_digit(TOP_DIGITS[id]);
    }
}

static void on_kp_bot_key(lv_event_t *e)
{
    uint32_t id = lv_buttonmatrix_get_selected_button(lv_event_get_target(e));
    if (id == 1u) {
        on_digit('0');
    } else if (id == 2u) {
        on_backspace();
    }
}

static void on_forgot_tap(lv_event_t *e)
{
    (void)e;
    show_mode(S_FORGOT);
}

static void on_forgot_back(lv_event_t *e)
{
    (void)e;
    if (muse_passcode_wait_left_ms() > 0) {
        show_mode(S_WAIT);
    } else {
        show_mode(S_KEYPAD);
    }
}

static void on_reset_tap(lv_event_t *e)
{
    (void)e;
    if (s_reset_armed && since(s_t_reset) < T_RESET_ARM_MS) {
        s_reset_armed = false;
        ESP_LOGW(TAG, "resetting pairing from Forgot PIN");
        muse_link_reset_setup();
        return;
    }
    s_reset_armed = true;
    s_t_reset = now_ms();
    lv_label_set_text_static(s_reset_lbl, "Tap again to reset");
}

static void anim_timer(lv_timer_t *t)
{
    (void)t;
    if (s_mode == S_WAIT) {
        if (muse_passcode_wait_left_ms() <= 0) {
            show_mode(S_KEYPAD);
        } else {
            update_wait_text();
        }
        return;
    }
    if (s_mode == S_FORGOT) {
        if (s_reset_armed && since(s_t_reset) >= T_RESET_ARM_MS) {
            s_reset_armed = false;
            lv_label_set_text_static(s_reset_lbl, "Reset pairing");
        }
        return;
    }
    if (s_mode != S_KEYPAD) return;

    if (s_submit_due && since(s_t_submit) >= T_SUBMIT_MS) {
        s_submit_due = false;
        submit_entry();
        return;
    }
    if (s_right_due && since(s_t_right) >= T_RIGHT_MS) {
        s_right_due = false;
        s_busy = false;
        s_was_locked = false;
        show_mode(S_NONE);
        muse_settings_ui_go_home();
        muse_ui_show_face();
        return;
    }
    if (s_wrong_phase == 1) {
        uint32_t el = since(s_t_wrong);
        if (el < T_SHAKE_MS) {
            /* 3 damped horizontal swings matching upstream shake language. */
            static const int8_t WAVE[] = { 0, 12, -12, 8, -8, 4, -4, 0 };
            int idx = (int)((el * 8u) / T_SHAKE_MS);
            if (idx > 7) idx = 7;
            lv_obj_set_x(s_dots_box, PIN_DOTS_X + WAVE[idx]);
        } else {
            lv_obj_set_x(s_dots_box, PIN_DOTS_X);
        }
        if (el >= T_DOTS_MS) {
            s_red = false;
            s_busy = false;
            s_wrong_phase = 2;
            clear_entry();
        }
    } else if (s_wrong_phase == 2 && since(s_t_wrong) >= T_PROMPT_MS) {
        s_wrong_phase = 0;
        set_prompt(default_prompt(), s_purpose == P_UNLOCK ? PIN_COLOR_DIM : PIN_COLOR_ACCENT);
    }
}

static lv_obj_t *make_pill_btn(lv_obj_t *parent, int y, int w, int h, uint32_t bg, uint32_t fg,
                               const char *text, lv_event_cb_t cb, lv_obj_t **lbl_out)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, PIN_CX - w / 2, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(PIN_COLOR_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_label_set_text_static(l, text);
    lv_obj_center(l);
    if (lbl_out) *lbl_out = l;
    return b;
}

/* ---------- muse_passcode_ui.h implementation ---------- */

void muse_passcode_ui_build(void)
{
    if (s_built) return;
    s_built = true;

    s_screen = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_screen);
    lv_obj_set_pos(s_screen, 0, 0);
    lv_obj_set_size(s_screen, PIN_SCREEN_W, PIN_SCREEN_H);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(PIN_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_screen, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);

    /* 100 px circular avatar at centre (233, 62) with lavender ring. */
    s_av_wrap = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_av_wrap);
    lv_obj_set_pos(s_av_wrap, PIN_AV_X, PIN_AV_Y);
    lv_obj_set_size(s_av_wrap, PIN_AV_PX, PIN_AV_PX);
    lv_obj_set_style_radius(s_av_wrap, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_av_wrap, lv_color_hex(PIN_COLOR_CARD), 0);
    lv_obj_set_style_bg_opa(s_av_wrap, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_av_wrap, lv_color_hex(PIN_COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(s_av_wrap, 2, 0);
    lv_obj_set_style_clip_corner(s_av_wrap, true, 0);
    lv_obj_remove_flag(s_av_wrap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    const lv_image_dsc_t *lock_dsc = muse_icon(MUSE_ICON_LOCK, 54);
    if (lock_dsc) {
        s_av_fallback = lv_image_create(s_av_wrap);
        lv_image_set_src(s_av_fallback, lock_dsc);
        lv_obj_set_style_image_recolor(s_av_fallback, lv_color_hex(PIN_COLOR_ACCENT), 0);
        lv_obj_set_style_image_recolor_opa(s_av_fallback, LV_OPA_COVER, 0);
        lv_image_set_scale(s_av_fallback, (uint32_t)((256 * 44) / 54));
        lv_obj_set_size(s_av_fallback, 44, 44);
        lv_obj_center(s_av_fallback);
        lv_obj_remove_flag(s_av_fallback, LV_OBJ_FLAG_CLICKABLE);
    } else {
        s_av_fallback = lv_label_create(s_av_wrap);
        lv_obj_set_style_text_font(s_av_fallback, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(s_av_fallback, lv_color_hex(PIN_COLOR_ACCENT), 0);
        lv_label_set_text_static(s_av_fallback, LV_SYMBOL_SETTINGS);
        lv_obj_center(s_av_fallback);
    }

    s_av_img = lv_image_create(s_av_wrap);
    lv_obj_set_size(s_av_img, PIN_AV_PX, PIN_AV_PX);
    lv_obj_center(s_av_img);
    lv_obj_add_flag(s_av_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_av_img, LV_OBJ_FLAG_CLICKABLE);

    /* 4 PIN dots centred at y=130. */
    s_dots_box = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_dots_box);
    lv_obj_set_pos(s_dots_box, PIN_DOTS_X, PIN_DOTS_Y);
    lv_obj_set_size(s_dots_box, PIN_DOTS_W, PIN_DOT_D);
    lv_obj_remove_flag(s_dots_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < MUSE_PASS_DIGITS; i++) {
        lv_obj_t *d = lv_obj_create(s_dots_box);
        lv_obj_remove_style_all(d);
        lv_obj_set_pos(d, i * PIN_DOT_PITCH, 0);
        lv_obj_set_size(d, PIN_DOT_D, PIN_DOT_D);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(d, 2, 0);
        lv_obj_set_style_border_color(d, lv_color_hex(PIN_COLOR_HOLLOW), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        s_dots[i] = d;
    }

    /* Compact prompt / error line in the 27 px gap below dots (empty on clean unlock). */
    s_prompt = lv_label_create(s_screen);
    lv_obj_set_pos(s_prompt, 60, PIN_PROMPT_Y);
    lv_obj_set_size(s_prompt, 346, PIN_PROMPT_H);
    lv_obj_set_style_text_font(s_prompt, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_prompt, lv_color_hex(PIN_COLOR_DIM), 0);
    lv_obj_set_style_text_align(s_prompt, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text_static(s_prompt, "");
    lv_obj_remove_flag(s_prompt, LV_OBJ_FLAG_CLICKABLE);

    /* Top 3 rows: 1-2-3 / 4-5-6 / 7-8-9, exact thirds 152w gap 5, 68 px tall. */
    static const char *const TOP_MAP[] = {
        "1", "2", "3", "\n",
        "4", "5", "6", "\n",
        "7", "8", "9", ""
    };
    static const muse_pam_kp_style_t TOP_STYLES[9] = {
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT, &lv_font_montserrat_28, 0, 0 },
    };
    static const muse_pam_kp_ctx_t TOP_CTX = { .count = 9, .styles = TOP_STYLES };
    s_kp_top = muse_pam_keypad_create(s_screen, 0, PIN_KP_TOP_Y,
                                      PIN_SCREEN_W, PIN_KP_TOP_H,
                                      PIN_KP_GAP, PIN_KP_GAP,
                                      TOP_MAP, &TOP_CTX, on_kp_top_key);
    lv_obj_remove_flag(s_kp_top, LV_OBJ_FLAG_GESTURE_BUBBLE);

    /* Bottom row: equal 68 px height, y=383..451 (blank | 0 | red backspace), labels centred at y=417. */
    static const char *const BOT_MAP[] = {
        " ", "0", LV_SYMBOL_BACKSPACE, ""
    };
    static const muse_pam_kp_style_t BOT_STYLES[3] = {
        { MUSE_PAM_KP_COLOR_BG,  MUSE_PAM_KP_COLOR_BG,     &lv_font_montserrat_20, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_TEXT,   &lv_font_montserrat_28, 0, 0 },
        { MUSE_PAM_KP_COLOR_KEY, MUSE_PAM_KP_COLOR_DANGER, &lv_font_montserrat_20, PIN_KP_DEL_OFS_X, 0 },
    };
    static const muse_pam_kp_ctx_t BOT_CTX = { .count = 3, .styles = BOT_STYLES };
    s_kp_bot = muse_pam_keypad_create(s_screen, 0, PIN_KP_BOT_Y,
                                      PIN_SCREEN_W, PIN_KP_BOT_H,
                                      PIN_KP_GAP, 0,
                                      BOT_MAP, &BOT_CTX, on_kp_bot_key);
    lv_buttonmatrix_set_button_ctrl(s_kp_bot, 0, LV_BUTTONMATRIX_CTRL_DISABLED);
    lv_obj_remove_flag(s_kp_bot, LV_OBJ_FLAG_GESTURE_BUBBLE);

    /* Rate-limit wait overlay (keeps avatar visible above). */
    s_wait_box = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_wait_box);
    lv_obj_set_pos(s_wait_box, 0, PIN_KP_TOP_Y);
    lv_obj_set_size(s_wait_box, PIN_SCREEN_W, PIN_SCREEN_H - PIN_KP_TOP_Y);
    lv_obj_set_style_bg_color(s_wait_box, lv_color_hex(PIN_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_wait_box, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_wait_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_wait_box, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *wt = lv_label_create(s_wait_box);
    lv_obj_set_style_text_font(wt, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(wt, lv_color_hex(PIN_COLOR_DANGER), 0);
    lv_label_set_text_static(wt, "Too many tries");
    lv_obj_align(wt, LV_ALIGN_TOP_MID, 0, 24);

    s_wait_lbl = lv_label_create(s_wait_box);
    lv_obj_set_style_text_font(s_wait_lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_wait_lbl, lv_color_hex(PIN_COLOR_TEXT), 0);
    lv_label_set_text_static(s_wait_lbl, "");
    lv_obj_align(s_wait_lbl, LV_ALIGN_TOP_MID, 0, 68);

    make_pill_btn(s_wait_box, 148, 220, 52, PIN_COLOR_CARD, PIN_COLOR_ACCENT,
                  "Forgot PIN?", on_forgot_tap, NULL);

    /* Forgot PIN overlay (honest reset-pairing path only). */
    s_forgot_box = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_forgot_box);
    lv_obj_set_pos(s_forgot_box, 0, PIN_KP_TOP_Y);
    lv_obj_set_size(s_forgot_box, PIN_SCREEN_W, PIN_SCREEN_H - PIN_KP_TOP_Y);
    lv_obj_set_style_bg_color(s_forgot_box, lv_color_hex(PIN_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_forgot_box, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_forgot_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_forgot_box, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *ft = lv_label_create(s_forgot_box);
    lv_obj_set_style_text_font(ft, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(ft, lv_color_hex(PIN_COLOR_TEXT), 0);
    lv_label_set_text_static(ft, "Forgot PIN?");
    lv_obj_align(ft, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t *fm = lv_label_create(s_forgot_box);
    lv_obj_set_width(fm, 330);
    lv_label_set_long_mode(fm, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(fm, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(fm, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(fm, lv_color_hex(PIN_COLOR_DIM), 0);
    lv_label_set_text_static(fm, "Resetting pairing erases Wi-Fi, pairing, and PIN.");
    lv_obj_align(fm, LV_ALIGN_TOP_MID, 0, 44);

    make_pill_btn(s_forgot_box, 126, 250, 52, PIN_COLOR_DANGER, 0xffffff,
                  "Reset pairing", on_reset_tap, &s_reset_lbl);
    make_pill_btn(s_forgot_box, 194, 180, 48, PIN_COLOR_CARD, PIN_COLOR_TEXT,
                  "Back", on_forgot_back, NULL);

    if (!s_timer) {
        s_timer = lv_timer_create(anim_timer, 50, NULL);
    }

    /* Booted while locked (persisted manual lock state). */
    s_was_locked = muse_passcode_locked();
    if (s_was_locked) {
        s_purpose = P_UNLOCK;
        show_mode(muse_passcode_wait_left_ms() > 0 ? S_WAIT : S_KEYPAD);
    }
}

void muse_passcode_ui_tick(bool face)
{
    (void)face;
    if (!s_built) return;

    /* Consume any queued manual lock request (e.g. double-tap or honeycomb Lock with no PIN set). */
    if (muse_passcode_take_lock_request()) {
        if (muse_passcode_on()) {
            muse_passcode_lock_now();
        } else if (!s_flow) {
            muse_passcode_ui_flow(MUSE_PASS_FLOW_LOCK_SETUP, NULL);
            return;
        }
    }

    /* Consume any keypad open request from input/voice tasks (lock screen already covers panel). */
    (void)muse_passcode_take_keypad_request();

    bool locked = muse_passcode_locked();
    if (locked && !s_was_locked) {
        s_was_locked = true;
        if (s_flow) {
            s_flow = false;
            s_lock_after_setup = false;
            s_done = NULL;
        }
        s_purpose = P_UNLOCK;
        clear_entry();
        show_mode(muse_passcode_wait_left_ms() > 0 ? S_WAIT : S_KEYPAD);
    } else if (!locked && s_was_locked) {
        s_was_locked = false;
        if (!s_flow) {
            show_mode(S_NONE);
        }
    } else if (locked && s_mode == S_NONE) {
        s_purpose = P_UNLOCK;
        show_mode(muse_passcode_wait_left_ms() > 0 ? S_WAIT : S_KEYPAD);
    }
}

void muse_passcode_ui_screen_off(void)
{
    if (!s_built) return;
    /* Manual-only: screen off never locks. If an unlocked Settings/Set-PIN flow
     * was open, cancel it cleanly; if locked, keep lock screen ready for wake. */
    if (s_flow && !muse_passcode_locked()) {
        finish_flow(false);
    } else if (muse_passcode_locked()) {
        clear_entry();
        s_red = false;
        s_wrong_phase = 0;
        if (s_mode == S_FORGOT) {
            show_mode(muse_passcode_wait_left_ms() > 0 ? S_WAIT : S_KEYPAD);
        }
    }
}

bool muse_passcode_ui_locked_face(void)
{
    return s_built && muse_passcode_locked();
}

bool muse_passcode_ui_covering(void)
{
    return s_built && (s_mode != S_NONE || muse_passcode_locked());
}

void muse_passcode_ui_flow(muse_pass_flow_t flow, void (*done)(bool changed))
{
    if (!s_built) {
        if (done) done(false);
        return;
    }
    s_done = done;
    s_flow = true;
    s_lock_after_setup = (flow == MUSE_PASS_FLOW_LOCK_SETUP);
    wipe(s_first, sizeof(s_first));
    clear_entry();
    s_red = false;
    s_wrong_phase = 0;

    if (flow == MUSE_PASS_FLOW_CHANGE) {
        s_purpose = P_VERIFY_CHANGE;
    } else if (flow == MUSE_PASS_FLOW_OFF) {
        s_purpose = P_VERIFY_OFF;
    } else {
        s_purpose = P_CHOOSE;
    }
    bool need_wait = (s_purpose == P_VERIFY_CHANGE || s_purpose == P_VERIFY_OFF) &&
                     muse_passcode_wait_left_ms() > 0;
    show_mode(need_wait ? S_WAIT : S_KEYPAD);
}

const char *muse_passcode_ui_page_name(void)
{
    if (!s_built) return NULL;
    if (s_mode == S_WAIT) return "wait";
    if (s_mode == S_FORGOT) return "forgot";
    if (s_mode == S_KEYPAD) return "keypad";
    return muse_passcode_locked() ? "locked" : NULL;
}

int muse_passcode_ui_bench_path(const char *keys, int *xs, int *ys, int max)
{
    (void)keys;
    (void)xs;
    (void)ys;
    (void)max;
    return 0;
}

bool muse_passcode_ui_bench_point(const char *what, muse_touch_gesture_t *g)
{
    (void)what;
    (void)g;
    return false;
}

#endif /* CONFIG_MUSE_PAM_PIN_LOCK */
