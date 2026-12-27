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
        self.assertIn("#define REPLY_SCROLL_H      296", src)
        self.assertIn("#define REPLY_SCROLL_Y      82", src)
        self.assertIn("#define REPLY_SCROLL_PAD    4", src)
        self.assertIn("REPLY_LABEL_W", src)
        self.assertIn("lv_obj_set_style_text_line_space(s_label, 6, 0);", src)
        self.assertIn("lv_color_hex(0xd8d2ff)", src)
        self.assertIn("lv_color_hex(0x8b84a8)", src)
        self.assertIn("#define REPLY_PILL_Y        386", src)
        self.assertIn("#define REPLY_PILL_H        40", src)
        self.assertIn("#define REPLY_DONE_ALONE_W  120", src)
        self.assertIn("#define REPLY_NEW_W         152", src)
        self.assertIn("#define REPLY_DONE_SBS_W    86", src)
        self.assertIn("lv_color_hex(0xa77dff)", src)
        self.assertIn("lv_color_hex(0x2e2552)", src)
        self.assertIn("lv_color_hex(0xf2efff)", src)
        self.assertIn("lv_obj_align(new_label, LV_ALIGN_CENTER, -12, 0);", src)
        self.assertIn("lv_obj_align(arrow, LV_ALIGN_CENTER, 54, 0);", src)
        self.assertIn("muse_ui_jump_face();", src)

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
#define LV_DIR_RIGHT 1
#define LV_DIR_VER 2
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
#define MUSE_REVIEW_CAP 256
#include "muse_reply_pop.h"

typedef struct lv_obj_t {
    int x, y, w, h, align, line_space, text_align, radius, shadow_w, opa, pad;
    uint32_t bg_color, text_color, flags;
    const lv_font_t *font;
    char text[MUSE_REVIEW_CAP];
    bool deleted;
    struct lv_obj_t *parent;
} lv_obj_t;

typedef struct lv_event_t { int unused; } lv_event_t;
typedef struct lv_anim_t {
    void *var;
    void (*exec_cb)(void *, int32_t);
    void (*completed_cb)(struct lv_anim_t *);
    int32_t start, end;
    uint32_t duration;
} lv_anim_t;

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

static lv_obj_t objs[32];
static unsigned obj_count;
static lv_obj_t *last_tile_set;
static int jump_face_calls;
static lv_obj_t *new_obj(void) { assert(obj_count < 32); return &objs[obj_count++]; }
static lv_obj_t *lv_tileview_add_tile(lv_obj_t *tv, int c, int r, int d) { (void)c; (void)r; (void)d; lv_obj_t *o = new_obj(); o->parent = tv; return o; }
static lv_obj_t *lv_obj_get_parent(lv_obj_t *o) { return o ? o->parent : NULL; }
static void lv_tileview_set_tile(lv_obj_t *tv, lv_obj_t *t, int anim) { (void)tv; (void)anim; last_tile_set = t; }
static void muse_ui_jump_face(void) { jump_face_calls++; }
static lv_obj_t *lv_label_create(lv_obj_t *p) { (void)p; return new_obj(); }
static lv_obj_t *lv_obj_create(lv_obj_t *p) { (void)p; return new_obj(); }
static lv_obj_t *lv_button_create(lv_obj_t *p) { (void)p; return new_obj(); }
static void lv_obj_delete(lv_obj_t *o) { o->deleted = true; }
static void lv_obj_remove_style_all(lv_obj_t *o) { (void)o; }
static void lv_obj_set_size(lv_obj_t *o, int w, int h) { o->w = w; o->h = h; }
static void lv_obj_set_width(lv_obj_t *o, int w) { o->w = w; }
static void lv_obj_set_y(lv_obj_t *o, int y) { o->y = y; }
static int lv_obj_get_height(lv_obj_t *o) { (void)o; return 40; }
static int lv_obj_get_scroll_y(lv_obj_t *o) { (void)o; return 12; }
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
static void muse_theme_set_style_bg_color(lv_obj_t *o, uint32_t c, int part) { (void)part; o->bg_color = c; }
static void muse_theme_set_style_text_color(lv_obj_t *o, uint32_t c, int part) { (void)part; o->text_color = c; }
static void lv_anim_init(lv_anim_t *a) { memset(a, 0, sizeof(*a)); }
static void lv_anim_set_var(lv_anim_t *a, void *v) { a->var = v; }
static void lv_anim_set_exec_cb(lv_anim_t *a, void (*cb)(void *, int32_t)) { a->exec_cb = cb; }
static void lv_anim_set_values(lv_anim_t *a, int32_t s, int32_t e) { a->start = s; a->end = e; }
static void lv_anim_set_duration(lv_anim_t *a, uint32_t d) { a->duration = d; }
static void lv_anim_path_ease_in_out(void) {}
static void lv_anim_set_path_cb(lv_anim_t *a, void (*p)(void)) { (void)a; (void)p; }
static lv_anim_t last_anim;
static void lv_anim_set_completed_cb(lv_anim_t *a, void (*cb)(lv_anim_t *)) { a->completed_cb = cb; }
static void lv_anim_start(lv_anim_t *a) { last_anim = *a; }
static void lv_anim_delete(void *v, void (*cb)(void *, int32_t)) { (void)v; (void)cb; }
static void *heap_caps_malloc(size_t n, uint32_t caps) { (void)caps; return malloc(n); }
static void heap_caps_free(void *p) { free(p); }

static const char *muse_lang_menu(const char *s) { return s; }
static const lv_font_t *muse_lang_montserrat(const lv_font_t *f) { return f; }
static const lv_font_t *muse_lang_label_font(const char *s, const lv_font_t *plain) { (void)s; return plain; }
static void muse_text_strip_markdown(char *s, size_t n) { (void)s; (void)n; }
static void muse_text_to_caption(char *s, size_t cap) { (void)s; (void)cap; }

static muse_review_snapshot_t mock_snap;
static char mock_text[MUSE_REVIEW_CAP];
static void muse_review_snapshot(char *out, size_t cap, muse_review_snapshot_t *snap) {
    *snap = mock_snap;
    if (mock_snap.available) snap->length = (uint32_t)strlen(mock_text);
    if (out && cap) snprintf(out, cap, "%s", mock_text);
}

typedef const lv_font_t *(*muse_latest_reply_font_t)(const char *text);
static const lv_font_t *next_fallback = &fake_caption_default;
static const lv_font_t *fake_font_for(const char *text) { (void)text; return next_fallback; }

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

    /* Object order: 0 tile, 1 title, 2 scroll, 3 body label, 4 new pill, 5 new_label, 6 arrow, 7 done pill, 8 done_label. */
    assert(objs[1].font == &lv_font_montserrat_18);
    assert(objs[1].text_color == 0x8b84a8);
    assert(objs[1].align == LV_ALIGN_TOP_MID && objs[1].y == 44);

    assert(objs[2].w == 330 && objs[2].h == 296);
    assert(objs[2].align == LV_ALIGN_TOP_MID && objs[2].y == 82);

    assert_body_font(s_label->font, &fake_caption_default);
    assert(s_label->w == 318 && s_label->line_space == 6);
    assert(s_label->text_color == 0xd8d2ff && s_label->text_align == LV_TEXT_ALIGN_LEFT);

    /* Hidden New pill: Done alone centered at y=386, 120x40. */
    assert(objs[4].flags & LV_OBJ_FLAG_HIDDEN);
    assert(objs[4].bg_color == 0x2e2552 || objs[4].bg_color == 0xa77dff);
    assert(objs[4].bg_color == 0xa77dff && objs[4].radius == 20);
    assert(objs[5].font == &lv_font_montserrat_20 && objs[5].x == -12);
    assert(objs[6].font == &lv_font_montserrat_20 && objs[6].x == 54);
    assert(objs[7].w == 120 && objs[7].h == 40 && objs[7].y == 386 && objs[7].x == 0);
    assert(objs[7].bg_color == 0x2e2552 && objs[7].radius == 20);
    assert(objs[8].font == &lv_font_montserrat_20 && objs[8].text_color == 0xf2efff);

    /* Side-by-side layout when New reply is visible: no overlap, symmetric around x=0. */
    set_new_pill_visible(true);
    assert(!(objs[4].flags & LV_OBJ_FLAG_HIDDEN));
    assert(objs[4].w == 152 && objs[4].h == 40 && objs[4].x == -47 && objs[4].y == 386);
    assert(objs[7].w == 86 && objs[7].h == 40 && objs[7].x == 80 && objs[7].y == 386);
    assert((objs[4].x + objs[4].w / 2) + 8 == (objs[7].x - objs[7].w / 2));
    set_new_pill_visible(false);

    /* Dismiss button calls muse_ui_jump_face and marks turn seen. */
    mock_snap = (muse_review_snapshot_t){ .available = true, .revision = 1, .epoch = 1, .turn = 7 };
    snprintf(mock_text, sizeof(mock_text), "Hello CJK");
    next_fallback = &fake_caption_cjk;
    muse_latest_reply_set_visible(true);
    const lv_font_t *first_font = s_label->font;
    assert_body_font(first_font, &fake_caption_cjk);

    done_cb(NULL);
    assert(jump_face_calls == 1);
    assert(muse_reply_pop_is_seen(&s_pop_state, 7, 1));

    /* Auto-pop fires on >90 bytes for a new turn while on Home, not for <=90 bytes. */
    muse_latest_reply_set_visible(false);
    muse_reply_pop_guards_t home = { .on_home = true };
    last_tile_set = NULL;
    mock_snap = (muse_review_snapshot_t){ .available = true, .revision = 2, .epoch = 1, .turn = 8 };
    memset(mock_text, 'x', 90);
    mock_text[90] = '\0';
    muse_latest_reply_tick_with_guards(&home);
    assert(last_tile_set == NULL);
    memset(mock_text, 'x', 91);
    mock_text[91] = '\0';
    mock_snap.revision = 3;
    muse_latest_reply_tick_with_guards(&home);
    assert(last_tile_set == s_tile);
    assert(s_visible);
    assert(strlen(s_label->text) == 91);

    /* Same turn growing after dismiss does not re-pop. */
    done_cb(NULL);
    muse_latest_reply_set_visible(false);
    last_tile_set = NULL;
    memset(mock_text, 'y', 140);
    mock_text[140] = '\0';
    mock_snap.revision = 4;
    muse_latest_reply_tick_with_guards(&home);
    assert(last_tile_set == NULL);

    /* During new_reply_cb transition, outgoing label keeps its CJK fallback
     * while the incoming label gets a distinct slot with the Latin fallback. */
    mock_snap = (muse_review_snapshot_t){ .available = true, .revision = 5, .epoch = 1, .turn = 9 };
    snprintf(mock_text, sizeof(mock_text), "Hello CJK");
    next_fallback = &fake_caption_cjk;
    load_reply();
    mock_snap.revision = 6;
    snprintf(mock_text, sizeof(mock_text), "Xin chao");
    next_fallback = &fake_caption_latin;
    new_reply_cb(NULL);
    assert(s_previous_label != NULL);
    assert(s_label->font != s_previous_label->font);
    assert_body_font(s_previous_label->font, &fake_caption_cjk);
    assert_body_font(s_label->font, &fake_caption_latin);
    finish_transition(NULL);

    /* Self-cycle guard: returning &lv_font_montserrat_18 clears fallback. */
    mock_snap.revision = 7;
    next_fallback = &lv_font_montserrat_18;
    new_reply_cb(NULL);
    assert_body_font(s_label->font, NULL);
    finish_transition(NULL);

    /* Unwrap guard: a Montserrat 18 copy with fallback skips redundant lookup. */
    lv_font_t wrapped_m18 = lv_font_montserrat_18;
    wrapped_m18.fallback = &fake_caption_latin;
    mock_snap.revision = 8;
    next_fallback = &wrapped_m18;
    new_reply_cb(NULL);
    assert_body_font(s_label->font, &fake_caption_latin);
    finish_transition(NULL);

    /* NULL callback guard. */
    s_font_for = NULL;
    mock_snap.revision = 9;
    new_reply_cb(NULL);
    assert_body_font(s_label->font, NULL);
    finish_transition(NULL);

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
