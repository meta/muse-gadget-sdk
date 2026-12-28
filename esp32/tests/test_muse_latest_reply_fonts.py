# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Verify Latest Reply uses Montserrat 18/20 with caption-font fallback intact."""

import os
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"


class LatestReplyFontsTest(unittest.TestCase):
    def test_no_unscii_kconfig_and_ui_boundaries(self):
        src = (MUSE / "muse_latest_reply.c").read_text()
        self.assertNotIn("unscii", src.lower())
        self.assertIn("lv_font_montserrat_18", src)
        self.assertIn("lv_font_montserrat_20", src)
        self.assertIn("#define REPLY_TITLE_Y       44", src)
        self.assertIn("#define REPLY_SCROLL_W      330", src)
        self.assertIn("#define REPLY_SCROLL_H      314", src)
        self.assertIn("#define REPLY_SCROLL_Y      82", src)
        self.assertIn("#define REPLY_SCROLL_PAD    4", src)
        self.assertIn("#define REPLY_LABEL_W       (REPLY_SCROLL_W - 2 * REPLY_SCROLL_PAD - 4)", src)
        self.assertIn("lv_obj_set_width(lbl, REPLY_LABEL_W);", src)
        self.assertIn("lv_obj_set_size(div, REPLY_LABEL_W, REPLY_DIVIDER_H);", src)
        self.assertIn("lv_obj_set_style_text_line_space(lbl, 6, 0);", src)
        self.assertIn("lv_color_hex(0xd8d2ff)", src)
        self.assertIn("lv_color_hex(0x8b84a8)", src)
        self.assertIn("#define REPLY_PILL_Y        386", src)
        self.assertIn("#define REPLY_PILL_H        40", src)
        self.assertIn("#define REPLY_NEW_W         160", src)
        self.assertIn("#define REPLY_NEW_EXT_CLICK 10", src)
        self.assertNotIn("s_done", src)
        self.assertNotIn("done_cb", src)
        self.assertNotIn("REPLY_DONE_", src)
        self.assertNotIn('"Done"', src)
        self.assertIn("LV_STATE_PRESSED", src)
        self.assertIn("lv_obj_set_ext_click_area(s_new, REPLY_NEW_EXT_CLICK);", src)
        self.assertIn("lv_obj_move_foreground(s_new);", src)
        self.assertIn("LV_OBJ_FLAG_SCROLL_CHAIN_VER", src)
        self.assertIn("lv_color_hex(0xa77dff)", src)
        self.assertIn("lv_color_hex(0x8a5cf6)", src)
        self.assertIn("lv_obj_align(new_label, LV_ALIGN_CENTER, -12, 0);", src)
        self.assertIn("lv_obj_align(arrow, LV_ALIGN_CENTER, 54, 0);", src)
        self.assertNotIn("muse_ui_jump_face();", src)
        self.assertNotIn("s_previous_display", src)
        self.assertNotIn("s_transition", src)
        self.assertNotIn("lv_anim_start", src)

        kconfig = (MUSE / "Kconfig").read_text()
        block = kconfig[kconfig.index("config MUSE_LATEST_REPLY"):]
        block = block[:block.index("\n\n")]
        self.assertIn("select LV_FONT_MONTSERRAT_18", block)

        ui = (MUSE / "muse_ui.c").read_text()
        self.assertIn("muse_latest_reply_build(s_tv, caption_font_for);", ui)
        self.assertIn("#define MUSE_CAPTION_MONTSERRAT_18 1", ui)
        self.assertIn("CONFIG_MUSE_BOARD_WAVESHARE_S3_175C && CONFIG_MUSE_LATEST_REPLY && CONFIG_LV_FONT_MONTSERRAT_18", ui)
        self.assertIn("return &lv_font_montserrat_18;", ui)
        self.assertIn("#if CONFIG_MUSE_CJK_FONT_24 || MUSE_CAPTION_MONTSERRAT_18", ui)

        sim_conf = (ROOT / "simulator" / "lv_conf.h").read_text()
        self.assertIn("#define LV_FONT_MONTSERRAT_18 1", sim_conf)

    def test_runtime_fonts_and_fallback_chain(self):
        harness = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct lv_font_t {
    int id;
    int line_height;
    int base_line;
    int get_glyph_dsc;
    const struct lv_font_t *fallback;
} lv_font_t;

static const lv_font_t lv_font_montserrat_18 = { 18, 21, 4, 180, NULL };
static const lv_font_t lv_font_montserrat_20 = { 20, 22, 4, 200, NULL };
static const lv_font_t fake_caption_default = { 101, 17, 2, 1010, NULL };
static const lv_font_t fake_caption_cjk = { 102, 17, 2, 1020, &fake_caption_default };
static const lv_font_t fake_caption_latin = { 103, 16, 2, 1030, NULL };

#define LV_SYMBOL_DOWN "\xef\x81\xb8"
#define LV_OBJ_FLAG_HIDDEN 1
#define LV_OBJ_FLAG_CLICKABLE 2
#define LV_OBJ_FLAG_SCROLL_CHAIN_VER 8
#define LV_OBJ_FLAG_SCROLL_ON_FOCUS 16
#define LV_STATE_PRESSED 32
#define LV_DIR_RIGHT 1
#define LV_DIR_VER 2
#define LV_OPA_30 76
#define LV_OPA_COVER 255
#define LV_SCROLLBAR_MODE_OFF 0
#define LV_SCROLLBAR_MODE_ACTIVE 1
#define LV_OBJ_FLAG_SCROLL_ELASTIC 4
#define LV_PART_SCROLLBAR 16
#define LV_ALIGN_TOP_MID 1
#define LV_ALIGN_CENTER 2
#define LV_LABEL_LONG_WRAP 1
#define LV_TEXT_ALIGN_LEFT 1
#define LV_ANIM_OFF 0
#define LV_EVENT_CLICKED 1
#define LV_COORD_MAX 32767
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define MUSE_REVIEW_HISTORY_MAX 10
#define MUSE_REVIEW_ENTRY_CAP 256
#define MUSE_REVIEW_CAP MUSE_REVIEW_ENTRY_CAP
#include "muse_reply_pop.h"

typedef struct lv_obj_t {
    int x, y, w, h, align, line_space, text_align, radius, shadow_w, opa, pad, ext_click, fg_count;
    uint32_t bg_color, bg_color_pressed, text_color, flags;
    const lv_font_t *font;
    char text[MUSE_REVIEW_ENTRY_CAP];
    bool deleted;
    struct lv_obj_t *parent;
} lv_obj_t;

typedef struct lv_event_t { int unused; } lv_event_t;

typedef struct {
    bool available;
    bool shortened;
    bool failed;
    uint32_t revision;
    uint32_t epoch;
    uint32_t withdrawn;
    uint32_t turn;
    uint32_t length;
} muse_review_snapshot_t;

typedef struct {
    char *text;
    size_t cap;
    size_t len;
    bool shortened;
} muse_review_history_entry_t;

static lv_obj_t objs[32];
static unsigned obj_count;
static lv_obj_t *last_tile_set;
static lv_obj_t *new_obj(void) { assert(obj_count < 32); return &objs[obj_count++]; }
static lv_obj_t *lv_tileview_add_tile(lv_obj_t *tv, int c, int r, int d) { (void)c; (void)r; (void)d; lv_obj_t *o = new_obj(); o->parent = tv; return o; }
static lv_obj_t *lv_obj_get_parent(lv_obj_t *o) { return o ? o->parent : NULL; }
static void lv_tileview_set_tile(lv_obj_t *tv, lv_obj_t *t, int anim) { (void)tv; (void)anim; last_tile_set = t; }
static lv_obj_t *lv_label_create(lv_obj_t *p) { (void)p; return new_obj(); }
static lv_obj_t *lv_obj_create(lv_obj_t *p) { (void)p; return new_obj(); }
static lv_obj_t *lv_button_create(lv_obj_t *p) { (void)p; lv_obj_t *o = new_obj(); o->flags = LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_VER | LV_OBJ_FLAG_SCROLL_ON_FOCUS; return o; }
static void lv_obj_remove_style_all(lv_obj_t *o) { (void)o; }
static void lv_obj_set_size(lv_obj_t *o, int w, int h) { o->w = w; o->h = h; }
static void lv_obj_set_width(lv_obj_t *o, int w) { o->w = w; }
static void lv_obj_set_y(lv_obj_t *o, int y) { o->y = y; }
static int lv_obj_get_height(lv_obj_t *o) { (void)o; return 40; }
static void lv_obj_scroll_to_y(lv_obj_t *o, int y, int anim) { (void)o; (void)y; (void)anim; }
static void lv_obj_update_layout(lv_obj_t *o) { (void)o; }
static void lv_obj_align(lv_obj_t *o, int a, int x, int y) { o->align = a; o->x = x; o->y = y; }
static void lv_obj_set_scrollbar_mode(lv_obj_t *o, int m) { (void)o; (void)m; }
static void lv_obj_set_scroll_dir(lv_obj_t *o, int d) { (void)o; (void)d; }
static void lv_obj_add_flag(lv_obj_t *o, uint32_t f) { o->flags |= f; }
static void lv_obj_remove_flag(lv_obj_t *o, uint32_t f) { o->flags &= ~f; }
static void lv_obj_set_flag(lv_obj_t *o, uint32_t f, bool on) { if (on) lv_obj_add_flag(o, f); else lv_obj_remove_flag(o, f); }
static void lv_obj_set_style_bg_opa(lv_obj_t *o, int opa, int part) { (void)part; o->opa = opa; }
static void lv_obj_set_style_pad_all(lv_obj_t *o, int p, int part) { (void)part; o->pad = p; }
static void lv_obj_set_style_width(lv_obj_t *o, int w, int part) { (void)o; (void)w; (void)part; }
static void lv_obj_set_style_radius(lv_obj_t *o, int r, int part) { (void)part; o->radius = r; }
static void lv_obj_set_style_shadow_width(lv_obj_t *o, int w, int part) { (void)part; o->shadow_w = w; }
static void lv_obj_set_ext_click_area(lv_obj_t *o, int px) { o->ext_click = px; }
static void lv_obj_move_foreground(lv_obj_t *o) { o->fg_count++; }
static void lv_obj_set_style_text_font(lv_obj_t *o, const lv_font_t *f, int part) { (void)part; o->font = f; }
static void lv_obj_set_style_text_line_space(lv_obj_t *o, int s, int part) { (void)part; o->line_space = s; }
static void lv_obj_set_style_text_align(lv_obj_t *o, int a, int part) { (void)part; o->text_align = a; }
static void lv_obj_add_event_cb(lv_obj_t *o, void (*cb)(lv_event_t *), int ev, void *user) { (void)o; (void)cb; (void)ev; (void)user; }
static void lv_label_set_text(lv_obj_t *o, const char *t) { snprintf(o->text, sizeof(o->text), "%s", t); }
static void lv_label_set_text_static(lv_obj_t *o, const char *t) { snprintf(o->text, sizeof(o->text), "%s", t); }
static const char *lv_label_get_text(lv_obj_t *o) { return o->text; }
static void lv_label_set_long_mode(lv_obj_t *o, int m) { (void)o; (void)m; }
static uint32_t lv_color_black(void) { return 0; }
static uint32_t lv_color_hex(uint32_t c) { return c; }
static void muse_theme_set_style_bg_color(lv_obj_t *o, uint32_t c, int part) {
    if (part == LV_STATE_PRESSED) o->bg_color_pressed = c;
    else o->bg_color = c;
}
static void muse_theme_set_style_text_color(lv_obj_t *o, uint32_t c, int part) { (void)part; o->text_color = c; }
static void *heap_caps_malloc(size_t n, uint32_t caps);

static const char *muse_lang_menu(const char *s) { return s; }
static const lv_font_t *muse_lang_montserrat(const lv_font_t *f) { return f; }
static const lv_font_t *muse_lang_label_font(const char *s, const lv_font_t *plain) { (void)s; return plain; }
static void muse_text_strip_markdown(char *s, size_t n) { (void)s; (void)n; }
static void muse_text_to_caption(char *s, size_t cap) { (void)s; (void)cap; }

static muse_review_snapshot_t mock_snap;
static char mock_texts[MUSE_REVIEW_HISTORY_MAX][MUSE_REVIEW_ENTRY_CAP];
static size_t mock_count;
static size_t last_alloc_bytes;
static void *tracking_malloc(size_t n, uint32_t caps) {
    (void)caps;
    last_alloc_bytes = n;
    return malloc(n);
}
static void *heap_caps_malloc(size_t n, uint32_t caps) { return tracking_malloc(n, caps); }
static void muse_review_snapshot(char *out, size_t cap, muse_review_snapshot_t *snap) {
    *snap = mock_snap;
    if (mock_snap.available && mock_count) {
        snap->length = (uint32_t)strlen(mock_texts[0]);
    } else {
        snap->turn = 0;
        snap->length = 0;
    }
    if (out && cap) snprintf(out, cap, "%s", mock_count ? mock_texts[0] : "");
}
static void muse_review_history_snapshot(muse_review_history_entry_t *entries, size_t max_entries,
                                         size_t *out_count, muse_review_snapshot_t *snap) {
    *snap = mock_snap;
    if (mock_snap.available && mock_count) {
        snap->length = (uint32_t)strlen(mock_texts[0]);
    } else {
        snap->turn = 0;
        snap->length = 0;
    }
    size_t n = mock_count < max_entries ? mock_count : max_entries;
    if (entries) {
        for (size_t i = 0; i < n; i++) {
            entries[i].len = (size_t)snprintf(entries[i].text, entries[i].cap, "%s", mock_texts[i]);
            entries[i].shortened = false;
        }
    }
    if (out_count) *out_count = n;
}

typedef const lv_font_t *(*muse_latest_reply_font_t)(const char *text);
static const lv_font_t *fake_wrapped_font;
static const lv_font_t *fake_font_for(const char *text) {
    if (fake_wrapped_font && strstr(text, "WRAP")) return fake_wrapped_font;
    if (strstr(text, "CJK")) return &fake_caption_cjk;
    if (strstr(text, "Latin")) return &fake_caption_latin;
    if (strstr(text, "SELF")) return &lv_font_montserrat_18;
    return &fake_caption_default;
}

#include "body.inc"

static void assert_body_font(const lv_font_t *f, const lv_font_t *want_fb) {
    assert(f != NULL);
    assert(f != &lv_font_montserrat_18);
    assert(f->id == lv_font_montserrat_18.id);
    assert(f->get_glyph_dsc == lv_font_montserrat_18.get_glyph_dsc);
    assert(f->line_height == lv_font_montserrat_18.line_height);
    assert(f->base_line == lv_font_montserrat_18.base_line);
    assert(f->fallback == want_fb);
}

int main(void) {
    lv_obj_t tv = {0};
    muse_latest_reply_build(&tv, fake_font_for);

    /* Object order: 0 tile, 1 title, 2 scroll, 3..21 labels/dividers (10+9),
     * 22 new pill, 23 new_label, 24 arrow. No Done pill. */
    assert(obj_count == 25);
    assert(objs[1].font == &lv_font_montserrat_18);
    assert(objs[1].text_color == 0x8b84a8);
    assert(objs[1].align == LV_ALIGN_TOP_MID && objs[1].y == 44);

    assert(objs[2].w == 330 && objs[2].h == 314);
    assert(objs[2].align == LV_ALIGN_TOP_MID && objs[2].y == 82);

    assert_body_font(s_labels[0]->font, &fake_caption_default);
    assert(s_labels[0]->w == 318 && s_labels[0]->line_space == 6);
    assert(s_labels[0]->text_color == 0xd8d2ff && s_labels[0]->text_align == LV_TEXT_ALIGN_LEFT);
    for (size_t i = 0; i < MUSE_REVIEW_HISTORY_MAX; i++) {
        assert(s_labels[i]->w == 318);
    }
    for (size_t i = 0; i < MUSE_REVIEW_HISTORY_MAX - 1; i++) {
        assert(s_dividers[i]->w == 318 && s_dividers[i]->h == REPLY_DIVIDER_H);
    }

    /* New pill hidden initially, configured for reliable taps. */
    assert(objs[22].flags & LV_OBJ_FLAG_HIDDEN);
    assert(objs[22].flags & LV_OBJ_FLAG_CLICKABLE);
    assert(!(objs[22].flags & (LV_OBJ_FLAG_SCROLL_CHAIN_VER | LV_OBJ_FLAG_SCROLL_ON_FOCUS)));
    assert(objs[22].ext_click == REPLY_NEW_EXT_CLICK);
    assert(objs[22].bg_color == 0xa77dff && objs[22].bg_color_pressed == 0x8a5cf6 && objs[22].radius == 20);
    assert(objs[23].font == &lv_font_montserrat_20 && objs[23].x == -12);
    assert(objs[24].font == &lv_font_montserrat_20 && objs[24].x == 54);

    /* Shown New reply pill sits alone, centered at y=386, 160x40, raised above scroll. */
    set_new_pill_visible(true);
    assert(!(objs[22].flags & LV_OBJ_FLAG_HIDDEN));
    assert(objs[22].w == 160 && objs[22].h == 40 && objs[22].x == 0 && objs[22].y == 386);
    assert(objs[22].fg_count >= 1);
    set_new_pill_visible(false);

    /* Three simultaneous entries keep independent font fallbacks and symmetric dividers. */
    mock_snap = (muse_review_snapshot_t){ .available = true, .revision = 1, .epoch = 1, .turn = 7 };
    mock_count = 3;
    snprintf(mock_texts[0], sizeof(mock_texts[0]), "Hello CJK");
    snprintf(mock_texts[1], sizeof(mock_texts[1]), "Hello Latin");
    snprintf(mock_texts[2], sizeof(mock_texts[2]), "Hello SELF");
    muse_latest_reply_set_visible(true);
    assert(last_alloc_bytes == REPLY_DISPLAY_BYTES);
    assert_body_font(s_labels[0]->font, &fake_caption_cjk);
    assert_body_font(s_labels[1]->font, &fake_caption_latin);
    assert_body_font(s_labels[2]->font, NULL); /* self-cycle guard */
    assert(s_labels[0]->font != s_labels[1]->font);
    assert(s_labels[1]->font != s_labels[2]->font);
    assert(s_labels[0]->y == 0);
    assert(s_dividers[0]->y == 40 + REPLY_DIVIDER_GAP && !(s_dividers[0]->flags & LV_OBJ_FLAG_HIDDEN));
    assert(s_labels[1]->y == 40 + 2 * REPLY_DIVIDER_GAP + REPLY_DIVIDER_H);
    assert(s_dividers[1]->y == s_labels[1]->y + 40 + REPLY_DIVIDER_GAP);
    assert(s_labels[2]->y == s_labels[1]->y + 40 + 2 * REPLY_DIVIDER_GAP + REPLY_DIVIDER_H);
    assert(s_labels[3]->flags & LV_OBJ_FLAG_HIDDEN);
    assert(s_dividers[2]->flags & LV_OBJ_FLAG_HIDDEN);
    for (size_t i = 3; i < MUSE_REVIEW_HISTORY_MAX; i++) {
        assert((s_labels[i]->flags & LV_OBJ_FLAG_HIDDEN) && s_labels[i]->y == 0);
    }
    for (size_t i = 2; i < MUSE_REVIEW_HISTORY_MAX - 1; i++) {
        assert((s_dividers[i]->flags & LV_OBJ_FLAG_HIDDEN) && s_dividers[i]->y == 0);
    }

    /* Leaving Latest Reply (swipe exit) marks both shown turn and any newer arrived turn seen. */
    mock_snap.turn = 11;
    mock_snap.revision = 100;
    muse_latest_reply_set_visible(false);
    assert(muse_reply_pop_is_seen(&s_pop_state, 11, 1));
    muse_latest_reply_set_visible(true);

    /* Shrinking from 10 entries to 3 (and to empty) resets hidden labels/dividers to y=0. */
    mock_count = MUSE_REVIEW_HISTORY_MAX;
    for (size_t i = 0; i < MUSE_REVIEW_HISTORY_MAX; i++) {
        snprintf(mock_texts[i], sizeof(mock_texts[i]), "Entry %zu", i);
    }
    mock_snap.revision = 2;
    new_reply_cb(NULL);
    assert(s_labels[9]->y > 0 && !(s_labels[9]->flags & LV_OBJ_FLAG_HIDDEN));
    assert(s_dividers[8]->y > 0 && !(s_dividers[8]->flags & LV_OBJ_FLAG_HIDDEN));

    mock_count = 3;
    mock_snap.revision = 3;
    new_reply_cb(NULL);
    for (size_t i = 3; i < MUSE_REVIEW_HISTORY_MAX; i++) {
        assert((s_labels[i]->flags & LV_OBJ_FLAG_HIDDEN) && s_labels[i]->y == 0);
    }
    for (size_t i = 2; i < MUSE_REVIEW_HISTORY_MAX - 1; i++) {
        assert((s_dividers[i]->flags & LV_OBJ_FLAG_HIDDEN) && s_dividers[i]->y == 0);
    }

    mock_count = 0;
    mock_snap.available = false;
    mock_snap.revision = 4;
    new_reply_cb(NULL);
    assert(!(s_labels[0]->flags & LV_OBJ_FLAG_HIDDEN) && s_labels[0]->y == 0);
    for (size_t i = 1; i < MUSE_REVIEW_HISTORY_MAX; i++) {
        assert((s_labels[i]->flags & LV_OBJ_FLAG_HIDDEN) && s_labels[i]->y == 0);
    }
    for (size_t i = 0; i < MUSE_REVIEW_HISTORY_MAX - 1; i++) {
        assert((s_dividers[i]->flags & LV_OBJ_FLAG_HIDDEN) && s_dividers[i]->y == 0);
    }

    /* Auto-pop fires on >90 bytes for a new turn while on Home, not for <=90 bytes,
     * and renders the FULL history list newest-first with scroll at top. */
    muse_latest_reply_set_visible(false);
    muse_reply_pop_guards_t home = { .on_home = true };
    last_tile_set = NULL;
    mock_snap = (muse_review_snapshot_t){ .available = true, .revision = 5, .epoch = 1, .turn = 8 };
    mock_count = 2;
    memset(mock_texts[0], 'x', 90);
    mock_texts[0][90] = '\0';
    snprintf(mock_texts[1], sizeof(mock_texts[1]), "Older reply kept below");
    muse_latest_reply_tick_with_guards(&home);
    assert(last_tile_set == NULL);
    memset(mock_texts[0], 'x', 91);
    mock_texts[0][91] = '\0';
    mock_snap.revision = 6;
    muse_latest_reply_tick_with_guards(&home);
    assert(last_tile_set == s_tile);
    assert(s_visible);
    assert(s_shown_count == 2);
    assert(strlen(s_labels[0]->text) == 91);
    assert(strcmp(s_labels[1]->text, "Older reply kept below") == 0);
    assert(!(s_dividers[0]->flags & LV_OBJ_FLAG_HIDDEN));
    assert(s_labels[2]->flags & LV_OBJ_FLAG_HIDDEN);

    /* Same turn growing after swipe exit does not re-pop. */
    muse_latest_reply_set_visible(false);
    assert(muse_reply_pop_is_seen(&s_pop_state, 8, 1));
    last_tile_set = NULL;
    memset(mock_texts[0], 'y', 140);
    mock_texts[0][140] = '\0';
    mock_snap.revision = 7;
    muse_latest_reply_tick_with_guards(&home);
    assert(last_tile_set == NULL);

    /* Unwrap guard: a Montserrat 18 copy with fallback skips redundant lookup. */
    lv_font_t wrapped_m18 = lv_font_montserrat_18;
    wrapped_m18.fallback = &fake_caption_latin;
    mock_snap = (muse_review_snapshot_t){ .available = true, .revision = 8, .epoch = 1, .turn = 9 };
    mock_count = 1;
    snprintf(mock_texts[0], sizeof(mock_texts[0]), "WRAP");
    s_font_for = NULL;
    /* Use a dedicated callback returning wrapped_m18. */
    fake_wrapped_font = &wrapped_m18;
    s_font_for = fake_font_for;
    new_reply_cb(NULL);
    assert_body_font(s_labels[0]->font, &fake_caption_latin);
    fake_wrapped_font = NULL;

    /* NULL callback guard. */
    s_font_for = NULL;
    mock_count = 3;
    mock_snap.available = true;
    mock_snap.revision = 9;
    new_reply_cb(NULL);
    assert_body_font(s_labels[0]->font, NULL);

    free(s_display);
    return 0;
}
"""
        src = (MUSE / "muse_latest_reply.c").read_text()
        body = src[src.index("/* Full-screen round-safe geometry"):]
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            (stage / "body.inc").write_text(body)
            (stage / "harness.c").write_text(harness)
            exe = stage / "harness"
            cc = shlex.split(os.environ.get("CC", "cc"))
            build = subprocess.run(
                cc + ["-std=gnu11", "-Wall", "-Wextra", "-Werror",
                      "-I", str(stage), "-I", str(MUSE), str(stage / "harness.c"), "-o", str(exe)],
                capture_output=True, text=True,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
