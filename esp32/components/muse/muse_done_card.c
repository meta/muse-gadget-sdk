/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0.
 */

/* Wave Charm done-card overlay (pam.done_card). Procedural LVGL objects only:
 * no stored images, no canvas, no extra framebuffer; the card is a handful of
 * lv_obj on the top layer, hidden while idle. Policy is in muse_done_card.h. */

#include "muse_done_card_ui.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "muse_settings.h"
#if CONFIG_MUSE_APP_TONE
#include "muse_voice.h"
#endif

#define REF 466   /* the approved mock's panel; every position scales from it */
#define STROKES 3
#define FADE_MS 250

typedef struct { int8_t x, y; } pt_t;
typedef struct { uint8_t n; bool accent; const pt_t *p; } stroke_t;
typedef struct {
    stroke_t s[STROKES];
    uint8_t box;   /* 0 none, 1 envelope outline, 2 clock ring */
} icon_t;

/* Line-art in a 64 px box. */
static const pt_t ARROW_DN[] = { { 32, 6 }, { 32, 40 } }, HEAD_DN[] = { { 18, 26 }, { 32, 40 }, { 46, 26 } };
static const pt_t ARROW_UP[] = { { 32, 44 }, { 32, 10 } }, HEAD_UP[] = { { 18, 24 }, { 32, 10 }, { 46, 24 } };
static const pt_t TRAY[] = { { 12, 46 }, { 12, 56 }, { 52, 56 }, { 52, 46 } };
static const pt_t FLAP[] = { { 6, 16 }, { 32, 36 }, { 58, 16 } };
static const pt_t HOUR[] = { { 32, 32 }, { 32, 16 } }, MINUTE[] = { { 32, 32 }, { 43, 38 } };
static const pt_t CHECK[] = { { 10, 34 }, { 26, 48 }, { 54, 16 } };
static const pt_t X1[] = { { 16, 16 }, { 48, 48 } }, X2[] = { { 48, 16 }, { 16, 48 } };
#define ST(a, acc) { sizeof(a) / sizeof((a)[0]), acc, a }
static const icon_t ICON[MUSE_DONE_TYPES] = {
    [MUSE_DONE_MONEY_OUT]    = { { ST(ARROW_DN, false), ST(HEAD_DN, false), ST(TRAY, true) }, 0 },
    [MUSE_DONE_MONEY_IN]     = { { ST(ARROW_UP, false), ST(HEAD_UP, false), ST(TRAY, true) }, 0 },
    [MUSE_DONE_MESSAGE_SENT] = { { ST(FLAP, true) }, 1 },
    [MUSE_DONE_REMINDER_SET] = { { ST(HOUR, true), ST(MINUTE, false) }, 2 },
    [MUSE_DONE_DONE]         = { { ST(CHECK, false) }, 0 },
    [MUSE_DONE_FAILED]       = { { ST(X1, false), ST(X2, false) }, 0 },
};

/* Headline ladder: the card-charset subset Montserrat at 56/44/36 px (2 bpp, ~45 KiB of flash in all),
 * then the built-in 28/20/16/14 as the fallback rungs. The subset rungs are skipped for text with a
 * character outside the subset (muse_done_text_in_subset), which would draw as tofu. */
extern const lv_font_t muse_font_done_56, muse_font_done_44, muse_font_done_36;
#define MAIN_SUBSET_RUNGS 3
static const lv_font_t *const MAIN_LADDER[] = { &muse_font_done_56, &muse_font_done_44, &muse_font_done_36,
                                                &lv_font_montserrat_28, &lv_font_montserrat_20,
                                                &lv_font_montserrat_16, &lv_font_montserrat_14 };
static const lv_font_t *const SUB_LADDER[] = { &lv_font_montserrat_28, &lv_font_montserrat_20,
                                               &lv_font_montserrat_16, &lv_font_montserrat_14 };
#define LADDER_LEN(a) ((int)(sizeof(a) / sizeof((a)[0])))

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static muse_done_ctl_t s_ctl;   /* under s_lock */
static lv_obj_t *s_root, *s_ring, *s_badge, *s_box, *s_eyebrow, *s_main, *s_sub;
static lv_obj_t *s_line[STROKES];
static lv_point_precise_t s_pts[STROKES][4];
static int s_w, s_h;
static uint32_t s_shown_at;
static int s_notes_played;
static muse_done_type_t s_type;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static int sc(int v) { return v * s_w / REF; }

muse_done_err_t muse_done_card_receive(const char *type, const char *main_text, const char *subline)
{
    muse_done_card_t card;
    muse_done_err_t err = muse_done_card_parse(type, main_text, subline, &card);
    if (err != MUSE_DONE_OK) return err;
    uint32_t now = now_ms();
    portENTER_CRITICAL(&s_lock);
    muse_done_receive(&s_ctl, &card, now);
    portEXIT_CRITICAL(&s_lock);
    return MUSE_DONE_OK;
}

void muse_done_card_forget(void)
{
#if CONFIG_MUSE_APP_TONE
    muse_voice_stop_tone();
#endif
    portENTER_CRITICAL(&s_lock);
    muse_done_forget(&s_ctl);
    portEXIT_CRITICAL(&s_lock);
}

static void fade_cb(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }

static void on_tap(lv_event_t *e)
{
    (void)e;
#if CONFIG_MUSE_APP_TONE
    muse_voice_stop_tone();
#endif
    portENTER_CRITICAL(&s_lock);
    muse_done_dismiss(&s_ctl);
    portEXIT_CRITICAL(&s_lock);
    lv_anim_delete(s_root, fade_cb);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *plain(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, int w)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

void muse_done_card_build(lv_obj_t *parent, int w, int h)
{
    s_w = w;
    s_h = h;
    s_root = plain(parent, w, h);
    /* a swipe that starts on the card is a tap on it: never a scroll or gesture for the screen under */
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_center(s_root);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_root, on_tap, LV_EVENT_CLICKED, NULL);

    s_ring = plain(s_root, w - 2 * sc(14), h - 2 * sc(14));
    lv_obj_center(s_ring);
    lv_obj_set_style_radius(s_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_ring, 3, 0);
    lv_obj_set_style_border_opa(s_ring, 90, 0);   /* ~35% */

    int r = sc(52);
    s_badge = plain(s_root, 2 * r, 2 * r);
    lv_obj_align(s_badge, LV_ALIGN_TOP_MID, 0, sc(152) - r);
    lv_obj_set_style_radius(s_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_badge, 46, 0);       /* ~18% */
    lv_obj_set_style_border_width(s_badge, 3, 0);
    lv_obj_set_style_border_opa(s_badge, 161, 0);  /* ~63% */

    s_box = plain(s_badge, 10, 10);
    lv_obj_set_style_border_width(s_box, 4, 0);
    lv_obj_set_style_border_color(s_box, lv_color_white(), 0);
    lv_obj_set_style_border_opa(s_box, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_box, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < STROKES; i++) {
        s_line[i] = lv_line_create(s_badge);
        lv_obj_remove_style_all(s_line[i]);
        lv_obj_set_style_line_width(s_line[i], 4, 0);
        lv_obj_set_style_line_rounded(s_line[i], true, 0);
        lv_obj_remove_flag(s_line[i], LV_OBJ_FLAG_CLICKABLE);
    }

    s_eyebrow = label(s_root, w);
    lv_obj_set_style_text_font(s_eyebrow, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_letter_space(s_eyebrow, 3, 0);
    s_main = label(s_root, sc(380));
    lv_obj_set_style_text_color(s_main, lv_color_white(), 0);
    s_sub = label(s_root, sc(330));
    lv_obj_set_style_text_color(s_sub, lv_color_white(), 0);
    lv_obj_set_style_text_opa(s_sub, 184, 0);      /* ~72% */
}

/* The first rung (from `first`) whose one-line width fits, else the last. */
static const lv_font_t *fit(const char *text, const lv_font_t *const *ladder, int first, int n, int width)
{
    for (int i = first; i < n; i++) {
        lv_point_t sz;
        lv_text_get_size(&sz, text, ladder[i], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (sz.x <= width) return ladder[i];
    }
    return ladder[n - 1];
}

static void place(lv_obj_t *l, int cy)
{
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, sc(cy) - lv_font_get_line_height(lv_obj_get_style_text_font(l, 0)) / 2);
}

static void draw(const muse_done_card_t *c)
{
    const muse_done_style_t *st = &MUSE_DONE_STYLE[c->type];
    lv_color_t accent = lv_color_hex(st->accent);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(st->bg), 0);
    lv_obj_set_style_border_color(s_ring, accent, 0);
    lv_obj_set_style_bg_color(s_badge, accent, 0);
    lv_obj_set_style_border_color(s_badge, accent, 0);

    lv_label_set_text(s_eyebrow, st->eyebrow);
    lv_obj_set_style_text_color(s_eyebrow, accent, 0);
    place(s_eyebrow, 66);
    lv_label_set_text(s_main, c->main);
    lv_obj_set_style_text_font(s_main, fit(c->main, MAIN_LADDER, muse_done_text_in_subset(c->main) ? 0 : MAIN_SUBSET_RUNGS,
                                                       LADDER_LEN(MAIN_LADDER), sc(380)), 0);
    place(s_main, 282);
    lv_label_set_text(s_sub, c->subline);
    lv_obj_set_style_text_font(s_sub, fit(c->subline, SUB_LADDER, 0, LADDER_LEN(SUB_LADDER), sc(330)), 0);
    place(s_sub, 352);

    /* the 64 px icon box, centred in the badge (sc() scales the points too) */
    int ox = sc(52) - sc(32), oy = ox;
    const icon_t *ic = &ICON[c->type];
    for (int i = 0; i < STROKES; i++) {
        const stroke_t *s = &ic->s[i];
        if (!s->n) {
            lv_obj_add_flag(s_line[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        for (int k = 0; k < s->n; k++) {
            s_pts[i][k].x = sc(s->p[k].x);
            s_pts[i][k].y = sc(s->p[k].y);
        }
        lv_line_set_points(s_line[i], s_pts[i], s->n);
        lv_obj_set_pos(s_line[i], ox, oy);
        lv_obj_set_style_line_color(s_line[i], s->accent ? accent : lv_color_white(), 0);
        lv_obj_remove_flag(s_line[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (ic->box == 1) {            /* envelope body */
        lv_obj_set_size(s_box, sc(52), sc(36));
        lv_obj_set_pos(s_box, ox + sc(6), oy + sc(14));
        lv_obj_set_style_radius(s_box, 6, 0);
    } else if (ic->box == 2) {     /* clock face */
        lv_obj_set_size(s_box, sc(56), sc(56));
        lv_obj_set_pos(s_box, ox + sc(4), oy + sc(4));
        lv_obj_set_style_radius(s_box, LV_RADIUS_CIRCLE, 0);
    }
    lv_obj_set_flag(s_box, LV_OBJ_FLAG_HIDDEN, !ic->box);
}

static void play(int idx)
{
#if CONFIG_MUSE_APP_TONE
    /* The app-tone mechanism (muse_voice_request_tone): mute, volume and calls are its own. */
    const muse_done_note_t *n = &MUSE_DONE_STYLE[s_type].note[idx];
    muse_voice_request_tone(n->hz, n->ms, 100);
#else
    (void)idx;
#endif
}

void muse_done_card_tick(const muse_done_guards_t *guards)
{
    if (!s_root) return;
    uint32_t now = now_ms();
    muse_done_card_t card;
    portENTER_CRITICAL(&s_lock);
    muse_done_action_t act = muse_done_tick(&s_ctl, guards, now);
    card = s_ctl.next;
    portEXIT_CRITICAL(&s_lock);
    if (act == MUSE_DONE_SHOW) {
        draw(&card);
        s_type = (muse_done_type_t)card.type;
        s_shown_at = now;
        s_notes_played = 0;
        lv_obj_remove_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_root);
        lv_anim_set_exec_cb(&a, fade_cb);
        lv_anim_set_values(&a, 0, LV_OPA_COVER);
        lv_anim_set_duration(&a, FADE_MS);
        lv_anim_start(&a);
    } else if (act == MUSE_DONE_HIDE) {
#if CONFIG_MUSE_APP_TONE
        muse_voice_stop_tone();
#endif
        lv_anim_delete(s_root, fade_cb);
        lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        s_notes_played = 2;
    }
    if (s_notes_played < 2 && !lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN)) {
        bool quiet = !muse_settings_speaker_on() || muse_settings_volume() <= 0;
        int due = muse_done_note_due(s_type, s_notes_played, now - s_shown_at, quiet);
        if (due >= 0) {
            play(due);
            s_notes_played++;
        } else if (quiet || !MUSE_DONE_STYLE[s_type].note[s_notes_played].ms) {
#if CONFIG_MUSE_APP_TONE
            if (quiet) muse_voice_stop_tone();
#endif
            s_notes_played = 2;
        }
    }
}
