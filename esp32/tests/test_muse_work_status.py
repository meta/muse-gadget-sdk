# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Exercise the actual work-status receiver and its freshness calculation."""

import os
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class WorkStatusTest(unittest.TestCase):
    def test_snapshot_validation_freshness_and_owner_change(self):
        source = (ROOT / "components/muse/muse_work_status.c").read_text()
        model = source[source.index("#define WORK_MAX"):source.index("static lv_obj_t *label")]
        app = (ROOT / "main/app.c").read_text()
        start = app.index('#if CONFIG_MUSE_PAM_WORK_STATUS\n    if (strcmp(command, "pam.work_status")')
        handler = app[start:app.index("#endif", start) + len("#endif")]
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
typedef int portMUX_TYPE;
typedef int lv_obj_t;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
static int64_t now;
static int64_t esp_timer_get_time(void) { return now; }
#define CONFIG_MUSE_VOICE_SESSION 1
static int pull_calls;
static bool pull_result = true;
static char pull_last[256];
static bool muse_chat_silent_status_turn(const char *text) {
    pull_calls++;
    strncpy(pull_last, text, sizeof(pull_last) - 1);
    pull_last[sizeof(pull_last) - 1] = '\0';
    return pull_result;
}
''' + model + r'''
#define CONFIG_MUSE_PAM_WORK_STATUS 1
static uint32_t live_session;
static uint32_t noise_ctrl_session_live(void) { return live_session; }
static uint32_t noise_ctrl_session_live_of(uint32_t generation) { return generation; }
static cJSON *command_error(const char *code, const char *message) {
    (void)code; (void)message;
    cJSON *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "ok", false);
    return result;
}
static cJSON *handle(const char *command, cJSON *params, uint32_t session_generation) {
    uint32_t work_epoch = muse_work_status_epoch();
''' + handler + r'''
    return NULL;
}
int main(void) {
    (void)s_title; (void)s_dot; (void)s_stale; (void)s_age; (void)s_stale_visible; (void)s_dot_color;
    char age[24];
    uint32_t owner = muse_work_status_epoch();
    assert(!work_stale(false, 0, 720000000));
    now = 1234567;
    assert(muse_work_status_receive(
        "[{\"title\":\"First\",\"status\":\"in_progress\",\"updated_at\":1704067200},"
        "{\"title\":\"Second\",\"status\":\"waiting_for_utsav\"},"
        "{\"title\":\"Third\",\"status\":\"done\"},"
        "{\"title\":\"Fourth\",\"status\":\"blocked\"}]", owner));
    assert(s_snapshot.received && s_snapshot.count == 4 && s_snapshot.received_us == now);
    assert(!strcmp(s_snapshot.item[0].title, "First"));
    assert(s_snapshot.item[0].state == WORK_PROGRESS && s_snapshot.item[1].state == WORK_WAITING);
    assert(s_snapshot.item[2].state == WORK_DONE && s_snapshot.item[3].state == WORK_BLOCKED);
    assert(s_snapshot.item[0].has_updated_at && s_snapshot.item[0].updated_at == 1704067200);
    assert(!s_snapshot.item[1].has_updated_at);
    assert(!work_stale(true, now, now - 1));
    assert(!work_stale(true, now, now + 719999999));
    assert(work_stale(true, now, now + 720000000));
    work_age(age, sizeof(age), false, 1704067200, 1704067200);
    assert(!age[0]);
    work_age(age, sizeof(age), true, 1704067200, 1704067199);
    assert(!age[0]);
    work_age(age, sizeof(age), true, 1704067201, 1704067200);
    assert(!strcmp(age, "just now"));
    work_age(age, sizeof(age), true, 1704067500, 1704067200);
    assert(!strcmp(age, "just now"));
    assert(work_has_recolor("#ff9ecb Sameer# Gemini key: secure transfer"));
    assert(work_has_recolor("#7ee0d2 Seven Sums# billing: Railway secrets"));
    assert(work_has_recolor("#ff9ecb A# #7ee0d2 B# ok"));
    assert(work_has_recolor("#FF9ECB Upper# ok"));
    assert(!work_has_recolor("PR #10 merged"));
    assert(!work_has_recolor("fix #a1b2c3 thing"));
    assert(!work_has_recolor("#ff9ecb #"));
    assert(!work_has_recolor("#ff9ecb "));
    assert(!work_has_recolor("#ff9ecb Sameer# PR #10"));
    assert(!work_has_recolor("Plain title"));
    work_age(age, sizeof(age), true, 1704067200, 1704067259);
    assert(!strcmp(age, "just now"));
    work_age(age, sizeof(age), true, 1704067200, 1704068100);
    assert(!strcmp(age, "15m ago"));
    work_age(age, sizeof(age), true, 1704067200, 1704074400);
    assert(!strcmp(age, "2h ago"));
    work_age(age, sizeof(age), true, 1704067200, 1704153600);
    assert(!strcmp(age, "1d ago"));
    work_age(age, sizeof(age), true, 0, 1704067200);
    assert(!strcmp(age, "999d+ ago"));
    assert(!muse_work_status_receive("[{\"title\":\"bad\",\"status\":\"done\",\"updated_at\":\"123\"}]", owner));
    assert(!muse_work_status_receive("[{\"title\":\"bad\",\"status\":\"done\",\"updated_at\":-1}]", owner));
    assert(!muse_work_status_receive("[{\"title\":\"bad\",\"status\":\"done\",\"updated_at\":1.5}]", owner));
    assert(!muse_work_status_receive("[{\"title\":\"bad\",\"status\":\"done\",\"updated_at\":253402300800}]", owner));
    assert(!muse_work_status_receive("[{\"title\":\"bad\",\"status\":\"other\"}]", owner));
    assert(!muse_work_status_receive("[{\"title\":\"bad\\nname\",\"status\":\"done\"}]", owner));
    assert(!muse_work_status_receive("[{\"title\":\"\",\"status\":\"done\"}]", owner));
    assert(!muse_work_status_receive(
        "[{\"title\":\"1\",\"status\":\"done\"},{\"title\":\"2\",\"status\":\"done\"},"
        "{\"title\":\"3\",\"status\":\"done\"},{\"title\":\"4\",\"status\":\"done\"},"
        "{\"title\":\"5\",\"status\":\"done\"}]", owner));
    assert(!muse_work_status_receive(
        "[{\"title\":\"1234567890123456789012345678901234567890123456789012345678901234\","
        "\"status\":\"done\"}]", owner));
    assert(!muse_work_status_receive("[] trailing", owner));
    assert(!muse_work_status_receive("{}", owner));
    assert(s_snapshot.count == 4 && !strcmp(s_snapshot.item[0].title, "First"));
    muse_work_status_forget();
    assert(!s_snapshot.received && !s_snapshot.count);
    assert(!muse_work_status_receive("[]", owner));
    assert(muse_work_status_receive("[]", muse_work_status_epoch()));
    assert(s_snapshot.received && !s_snapshot.count);
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "items_json", "[{\"title\":\"Live\",\"status\":\"done\"}]");
    live_session = 17;
    cJSON *result = handle("pam.work_status", params, 16);
    assert(!cJSON_IsTrue(cJSON_GetObjectItem(result, "ok")) && !s_snapshot.count);
    cJSON_Delete(result);
    result = handle("pam.work_status", params, 17);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(result, "ok")));
    assert(s_snapshot.count == 1 && !strcmp(s_snapshot.item[0].title, "Live"));
    cJSON_Delete(result);
    cJSON_Delete(params);
    assert(!muse_work_status_request_refresh(true, false, false));
    assert(pull_calls == 0);
    muse_work_status_forget();
    assert(muse_work_status_request_refresh(false, false, false));
    assert(pull_calls == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "status.c").write_text(code)
            result = subprocess.run(
                [*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(ROOT / "tests/link_fakes"), str(path / "status.c"),
                 str(ROOT / "tests/link_fakes/cJSON.c"), "-o", str(path / "status")],
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(path / "status")], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_quadrants_and_visible_freshness(self):
        source = (ROOT / "components/muse/muse_work_status.c").read_text()
        component = source[source.index("#define WORK_MAX"):]
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
static int64_t now;
static int64_t esp_timer_get_time(void) { return now; }
static time_t clock_seconds;
static time_t fake_time(time_t *p) { if (p) *p = clock_seconds; return clock_seconds; }
#define time fake_time
#define CONFIG_MUSE_VOICE_SESSION 1
static int pull_calls;
static bool pull_result = true;
static char pull_last[256];
static bool muse_chat_silent_status_turn(const char *text) {
    pull_calls++;
    strncpy(pull_last, text, sizeof(pull_last) - 1);
    pull_last[sizeof(pull_last) - 1] = '\0';
    return pull_result;
}
typedef int lv_font_t;
static const lv_font_t lv_font_montserrat_16 = 16, lv_font_montserrat_20 = 20;
typedef struct obj {
    int x, y, w, h, flags, mode, radius, align;
    unsigned expand;
    bool recolor;
    uint32_t color;
    uint32_t text_color;
    const lv_font_t *font;
    char text[128];
} lv_obj_t;
typedef lv_obj_t lv_label_t;
enum { LV_DIR_HOR = 1, LV_OPA_COVER = 255, LV_SCROLLBAR_MODE_OFF = 0,
       LV_OBJ_FLAG_SCROLLABLE = 1, LV_OBJ_FLAG_CLICKABLE = 2, LV_OBJ_FLAG_HIDDEN = 4,
       LV_LABEL_LONG_MODE_SCROLL_CIRCULAR = 3, LV_TEXT_ALIGN_CENTER = 1,
       LV_TEXT_ALIGN_LEFT = 2, LV_TEXT_ALIGN_RIGHT = 3, LV_RADIUS_CIRCLE = 99 };
static lv_obj_t objects[32];
static unsigned allocated;
static lv_obj_t *new_obj(void) { assert(allocated < 32); return &objects[allocated++]; }
static lv_obj_t *lv_obj_create(lv_obj_t *p) { (void)p; return new_obj(); }
static lv_obj_t *lv_label_create(lv_obj_t *p) { (void)p; return new_obj(); }
static lv_obj_t *lv_tileview_add_tile(lv_obj_t *p, int x, int y, int dir) {
    (void)p; (void)x; (void)y; (void)dir; return new_obj();
}
static void lv_obj_remove_style_all(lv_obj_t *o) { (void)o; }
static void lv_obj_set_pos(lv_obj_t *o, int x, int y) { o->x=x; o->y=y; }
static void lv_obj_set_size(lv_obj_t *o, int w, int h) { o->w=w; o->h=h; }
static void lv_obj_set_width(lv_obj_t *o, int w) { o->w=w; }
static void lv_obj_set_height(lv_obj_t *o, int h) { o->h=h; }
static void lv_obj_center(lv_obj_t *o) { (void)o; }
static void lv_obj_set_style_bg_color(lv_obj_t *o, uint32_t c, int s) { (void)s; o->color=c; }
static void lv_obj_set_style_bg_opa(lv_obj_t *o, int a, int s) { (void)o; (void)a; (void)s; }
static void lv_obj_set_style_pad_all(lv_obj_t *o, int p, int s) { (void)o; (void)p; (void)s; }
static void lv_obj_set_style_border_width(lv_obj_t *o, int p, int s) { (void)o; (void)p; (void)s; }
static void lv_obj_set_style_text_color(lv_obj_t *o, uint32_t c, int s) { (void)s; o->text_color=c; }
static void lv_obj_set_style_text_font(lv_obj_t *o, const lv_font_t *f, int s) { (void)s; o->font=f; }
static void lv_obj_set_style_text_align(lv_obj_t *o, int a, int s) { (void)s; o->align=a; }
static void lv_obj_set_style_radius(lv_obj_t *o, int r, int s) { (void)s; o->radius=r; }
static void lv_obj_set_scrollbar_mode(lv_obj_t *o, int m) { (void)o; (void)m; }
static void lv_obj_remove_flag(lv_obj_t *o, int f) { o->flags &= ~f; }
static void lv_obj_add_flag(lv_obj_t *o, int f) { o->flags |= f; }
static void lv_obj_set_flag(lv_obj_t *o, int f, bool set) {
    if (set) lv_obj_add_flag(o, f); else lv_obj_remove_flag(o, f);
}
static void lv_label_set_long_mode(lv_obj_t *o, int mode) { o->mode=mode; o->expand=1; }
static void lv_label_set_recolor(lv_obj_t *o, bool en) { o->recolor=en; }
static void lv_label_set_text(lv_obj_t *o, const char *s) { strcpy(o->text, s); }
static const char *lv_label_get_text(lv_obj_t *o) { return o->text; }
static uint32_t lv_color_black(void) { return 0; }
static uint32_t lv_color_white(void) { return 0xffffff; }
static uint32_t lv_color_hex(uint32_t c) { return c; }
static int lv_font_get_line_height(const lv_font_t *font) { (void)font; return 22; }
static const char *muse_lang_menu(const char *s) { return s; }
static const lv_font_t *muse_lang_label_font(const char *s, const lv_font_t *f) { (void)s; return f; }
void muse_work_status_tick(void);
''' + component + r'''
int main(void) {
    lv_obj_t root = {0};
    muse_work_status_build(&root);
    assert(objects[1].w == 466 && objects[1].h == 466);
    assert(objects[2].x == 232 && objects[2].h == 466);
    assert(objects[3].y == 232 && objects[3].w == 466);
    assert(!strcmp(s_title[0]->text, "Awaiting Pam"));
    for (unsigned i=0; i<4; i++) {
        int qx = i % 2 ? 251 : 75;
        int qy = i / 2 ? 281 : 75;
        lv_obj_t *t=s_title[i], *d=s_dot[i], *a=s_age[i], *st=s_stale[i];
        assert(t->x == qx && t->y == qy + 29 && t->w == 140 && t->h == 88);
        assert(t->align == LV_TEXT_ALIGN_LEFT && t->text_color == 0xffffff && t->font == &lv_font_montserrat_20);
        assert(t->mode == LV_LABEL_LONG_MODE_SCROLL_CIRCULAR && !t->expand);
        assert(!t->recolor);
        assert(d->radius == LV_RADIUS_CIRCLE && d->w == 12 && d->h == 12);
        assert(d->x == qx && d->y == qy + 3);
        assert(d->color == 0xb9b2ca && (st->flags & LV_OBJ_FLAG_HIDDEN));
        assert(a->x == qx + 20 && a->y == qy && a->w == 120 && a->align == LV_TEXT_ALIGN_LEFT);
        assert(a->font == &lv_font_montserrat_16 && a->text_color == 0xb9b2ca);
        assert(a->mode == LV_LABEL_LONG_MODE_SCROLL_CIRCULAR && a->expand);
        assert(st->x == qx + 96 && st->y == qy && st->w == 44 && st->align == LV_TEXT_ALIGN_RIGHT);
        assert(st->font == &lv_font_montserrat_16 && st->text_color == 0xb9b2ca);
        assert(!a->text[0]);
        for (int x=t->x; x<=t->x+t->w; x+=t->w)
            for (int y=t->y; y<=t->y+t->h; y+=t->h)
                assert((x-233)*(x-233)+(y-233)*(y-233) < 233*233);
        assert(i%2 ? t->x > 233 : t->x+t->w < 233);
        assert(i/2 ? t->y > 233 : t->y+t->h < 233);
        assert(i/2 ? t->y+t->h < 420 : t->y+t->h < 232);
    }
    clock_seconds=1704067200;
    assert(muse_work_status_receive(
        "[{\"title\":\"#ff9ecb Sameer# Gemini key: secure transfer\","
        "\"status\":\"in_progress\",\"updated_at\":1704067200},"
        "{\"title\":\"#7ee0d2 Seven Sums# billing: Railway secrets\","
        "\"status\":\"waiting_for_utsav\",\"updated_at\":1704067260},"
        "{\"title\":\"PR #10 merged\",\"status\":\"done\",\"updated_at\":1704067200},"
        "{\"title\":\"fix #a1b2c3 thing\",\"status\":\"blocked\"}]",
        muse_work_status_epoch()));
    muse_work_status_tick();
    assert(!strcmp(s_title[0]->text, "#ff9ecb Sameer# Gemini key: secure transfer"));
    assert(s_title[0]->recolor && s_title[1]->recolor);
    assert(!s_title[2]->recolor && !s_title[3]->recolor);
    assert(!strcmp(s_title[2]->text, "PR #10 merged"));
    assert(!strcmp(s_title[3]->text, "fix #a1b2c3 thing"));
    assert(s_dot[0]->color == 0x8bc4ff && s_dot[1]->color == 0xffd184);
    assert(s_dot[2]->color == 0xa2e2ad && s_dot[3]->color == 0xffa4a4);
    assert(!strcmp(s_age[0]->text, "just now"));
    assert(!strcmp(s_age[1]->text, "just now"));   /* future timestamp clamped */
    assert(!strcmp(s_age[2]->text, "just now"));
    assert(!s_age[3]->text[0]);
    clock_seconds+=900; muse_work_status_tick();
    assert(!strcmp(s_age[0]->text, "15m ago"));
    clock_seconds+=6300; muse_work_status_tick();
    assert(!strcmp(s_age[0]->text, "2h ago"));
    now=719999999; muse_work_status_tick();
    assert((s_stale[0]->flags & LV_OBJ_FLAG_HIDDEN) && s_age[0]->w == 120);
    now=720000000; muse_work_status_tick();
    assert(!(s_stale[0]->flags & LV_OBJ_FLAG_HIDDEN) && s_age[0]->w == 72);
    assert(s_age[0]->x + s_age[0]->w < s_stale[0]->x);
    assert(s_title[0]->y == 104 && s_title[0]->h == 88);   /* does not shift down when stale */
    assert(muse_work_status_receive("[]", muse_work_status_epoch()));
    muse_work_status_tick();
    assert(!strcmp(s_title[0]->text, "No item") && !s_title[0]->recolor && s_dot[0]->color == 0xb9b2ca && !s_age[0]->text[0]);
    assert((s_stale[0]->flags & LV_OBJ_FLAG_HIDDEN) && s_title[0]->y == 104 && s_age[0]->w == 120);
    muse_work_status_forget(); muse_work_status_tick();
    assert(!strcmp(s_title[0]->text, "Awaiting Pam") && !s_title[0]->recolor);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "status-ui.c").write_text(code)
            result = subprocess.run(
                [*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(ROOT / "tests/link_fakes"), str(path / "status-ui.c"),
                 str(ROOT / "tests/link_fakes/cJSON.c"), "-o", str(path / "status-ui")],
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(path / "status-ui")], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_pull_on_open_debounce_guards_and_edge_trigger(self):
        source = (ROOT / "components/muse/muse_work_status.c").read_text()
        model = source[source.index("#define WORK_MAX"):source.index("static lv_obj_t *label")]
        ui = (ROOT / "components/muse/muse_ui.c").read_text()
        sync_start = ui.index("static void work_status_sync_active(")
        sync_fn = ui[sync_start:ui.index("#endif\n\nstatic void update_chrome(", sync_start)]
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
typedef int portMUX_TYPE;
typedef int lv_obj_t;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
#define CONFIG_MUSE_PAM_WORK_STATUS 1
#define CONFIG_MUSE_VOICE_SESSION 1
#define CONFIG_MUSE_GADGET_BLE_LIVE_CALL 0
#define CONFIG_MUSE_VOICE_NOTE_TOGGLE 0
#define MUSE_MODE_IDLE 0
#define MUSE_MODE_LISTENING 1
static int64_t now;
static int64_t esp_timer_get_time(void) { return now; }
static int pull_calls;
static bool pull_result = true;
static char pull_last[256];
static bool muse_chat_silent_status_turn(const char *text) {
    pull_calls++;
    strncpy(pull_last, text, sizeof(pull_last) - 1);
    pull_last[sizeof(pull_last) - 1] = '\0';
    return pull_result;
}
''' + model + r'''
static lv_obj_t fake_face, fake_work;
static lv_obj_t *s_work_status = &fake_work;
static bool s_work_status_active;
static bool g_locked, g_locked_face, g_covering, g_in_call, g_holding, g_touch_down;
static bool s_touch_talk_down;
static int g_mode = MUSE_MODE_IDLE;
static bool muse_passcode_locked(void) { return g_locked; }
static bool muse_passcode_ui_locked_face(void) { return g_locked_face; }
static bool muse_passcode_ui_covering(void) { return g_covering; }
static bool muse_voice_in_call(void) { return g_in_call; }
static bool muse_home_holding(void) { return g_holding; }
static int muse_state_mode(float *s) { (void)s; return g_mode; }
''' + sync_fn + r'''
int main(void) {
    (void)s_title; (void)s_dot; (void)s_stale; (void)s_age; (void)s_stale_visible; (void)s_dot_color;
    (void)work_stale; (void)work_has_recolor; (void)work_age;
    const char *magic =
        "[Wave Charm status pull] Status screen opened. "
        "Refresh the work grid now via pam.work_status, then reply with one short line.";
    /* Boot on face: never triggers. */
    now = 5000000;
    work_status_sync_active(&fake_face);
    assert(pull_calls == 0);
    /* First enter (even <60 s after boot): fires once with exact magic message. */
    work_status_sync_active(&fake_work);
    assert(pull_calls == 1 && !strcmp(pull_last, magic));
    /* Staying on the tile past 60 s: does not re-fire on ticks. */
    now += 120000000;
    work_status_sync_active(&fake_work);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 1);
    /* Leave and re-enter within 60 s: debounced. */
    now = 5000000 + 59999999;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 1);
    /* Exactly 60 s later: fires again. */
    now = 5000000 + 60000000;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 2);
    /* Fresh snapshot (<60 s old) suppresses request. */
    now = 200000000;
    assert(muse_work_status_receive("[]", muse_work_status_epoch()));
    now = 259999999;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 2);
    now = 260000000;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    /* Guards skip without consuming debounce. */
    now = 400000000;
    g_locked = true;
    assert(!muse_work_status_request_refresh(true, false, false));
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    g_locked = false;
    g_locked_face = true;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    g_locked_face = false;
    g_covering = true;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    g_covering = false;
    g_in_call = true;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    g_in_call = false;
    g_holding = true;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    g_holding = false;
    s_touch_talk_down = true;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    s_touch_talk_down = false;
    g_mode = MUSE_MODE_LISTENING;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 3);
    g_mode = MUSE_MODE_IDLE;
    /* Offline / active-turn refusal does not burn debounce; next open retries. */
    muse_work_status_forget();
    pull_result = false;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 4 && !s_pull_sent);
    pull_result = true;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 5 && s_pull_sent && s_last_pull_us == now);
    /* Forget clears debounce. */
    muse_work_status_forget();
    now += 1000;
    work_status_sync_active(&fake_face);
    work_status_sync_active(&fake_work);
    assert(pull_calls == 6);
    /* Quiet unused test variable warning. */
    (void)g_touch_down;
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "status-pull.c").write_text(code)
            result = subprocess.run(
                [*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(ROOT / "tests/link_fakes"), str(path / "status-pull.c"),
                 str(ROOT / "tests/link_fakes/cJSON.c"), "-o", str(path / "status-pull")],
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(path / "status-pull")], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
        # Verify muse_ui_goto path syncs active state for work_status and leaving pages.
        goto = ui[ui.index("void muse_ui_goto("):ui.index("bool muse_ui_has_hold_region(")]
        self.assertIn('work_status_sync_active(!strcmp(page, "work_status") ? s_work_status : NULL);', goto)


if __name__ == "__main__":
    unittest.main()
