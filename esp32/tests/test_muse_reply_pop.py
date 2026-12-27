# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Host tests for full-screen long-reply auto-pop policy and review snapshot length."""

import os
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"


class ReplyPopTest(unittest.TestCase):
    def _build_and_run(self, c_src: str, sources=None, extra_flags=None):
        sources = sources or []
        extra_flags = extra_flags or []
        shims = r"""
#include <stddef.h>
#include <string.h>

/* Matches esp32/simulator/src/sim_platform.c for non-Apple hosts where
 * simulator/compat/string.h remaps strlcpy/strlcat to muse_sim_*. */
size_t muse_sim_strlcpy(char *dst, const char *src, size_t cap) {
    size_t len = strlen(src);
    if (cap) {
        size_t n = len < cap ? len : cap - 1;
        memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return len;
}

size_t muse_sim_strlcat(char *dst, const char *src, size_t cap) {
    size_t used = 0;
    while (used < cap && dst[used]) used++;
    if (used == cap) return used + strlen(src);
    return used + muse_sim_strlcpy(dst + used, src, cap - used);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            harness = stage / "harness.c"
            harness.write_text(c_src)
            shim_c = stage / "sim_str_shims.c"
            shim_c.write_text(shims)
            exe = stage / "harness"
            cc = shlex.split(os.environ.get("CC", "cc"))
            cmd = cc + [
                "-std=gnu11", "-Wall", "-Wextra", "-Werror",
            ] + extra_flags + [
                "-I", str(MUSE),
                "-I", str(ROOT / "simulator" / "compat"),
                str(harness),
                str(shim_c),
            ] + [str(s) for s in sources] + ["-o", str(exe)]
            build = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_pure_pop_policy(self):
        self._build_and_run(r"""
#include <assert.h>
#include "muse_reply_pop.h"

static muse_reply_pop_guards_t home_clear(void) {
    return (muse_reply_pop_guards_t){
        .locked = false,
        .in_call = false,
        .holding = false,
        .on_home = true,
        .asleep = false,
    };
}

int main(void) {
    assert(MUSE_FULLSCREEN_REPLY_MIN_CHARS == 91u);

    /* 90 bytes: no pop, does not consume the turn. */
    muse_reply_pop_state_t st = {0};
    muse_reply_pop_guards_t g = home_clear();
    muse_reply_pop_input_t in = { .turn = 1, .epoch = 0, .display_len = 90, .available = true };
    assert(!muse_reply_pop_should_open(&st, &in, &g));
    assert(!st.has_seen);

    /* 91 bytes on the same turn: crosses threshold -> pops once. */
    in.display_len = 91;
    assert(muse_reply_pop_should_open(&st, &in, &g));
    assert(muse_reply_pop_is_seen(&st, 1, 0));

    /* Same turn growing after pop/dismiss: no re-pop. */
    in.display_len = 250;
    assert(!muse_reply_pop_should_open(&st, &in, &g));
    in.display_len = 600;
    assert(!muse_reply_pop_should_open(&st, &in, &g));

    /* Explicit mark_seen suppresses an unseen turn. */
    muse_reply_pop_mark_seen(&st, 2, 0);
    in.turn = 2;
    in.display_len = 120;
    assert(!muse_reply_pop_should_open(&st, &in, &g));

    /* New turn re-arms pop. */
    in.turn = 3;
    in.display_len = 91;
    assert(muse_reply_pop_should_open(&st, &in, &g));

    /* New epoch re-arms pop even with the same turn id. */
    in.epoch = 1;
    assert(muse_reply_pop_should_open(&st, &in, &g));

    /* Unavailable snapshot never pops and never marks turn seen. */
    in.turn = 4;
    in.available = false;
    in.display_len = 500;
    assert(!muse_reply_pop_should_open(&st, &in, &g));
    assert(!muse_reply_pop_is_seen(&st, 4, 1));
    in.available = true;
    assert(muse_reply_pop_should_open(&st, &in, &g));

    /* Each guard blocks independently and prevents a surprise jump later. */
    for (int mask = 0; mask < 5; mask++) {
        muse_reply_pop_state_t gs = {0};
        muse_reply_pop_guards_t blocked = home_clear();
        if (mask == 0) blocked.locked = true;
        if (mask == 1) blocked.in_call = true;
        if (mask == 2) blocked.holding = true;
        if (mask == 3) blocked.on_home = false; /* Settings / Work Status / Latest Reply */
        if (mask == 4) blocked.asleep = true;

        muse_reply_pop_input_t gi = { .turn = 10 + (uint32_t)mask, .epoch = 1, .display_len = 140, .available = true };
        assert(!muse_reply_pop_should_open(&gs, &gi, &blocked));
        assert(muse_reply_pop_is_seen(&gs, gi.turn, gi.epoch));

        /* Clearing the guard for that same turn must NOT pop. */
        muse_reply_pop_guards_t clear = home_clear();
        assert(!muse_reply_pop_should_open(&gs, &gi, &clear));

        /* A subsequent turn DOES pop once guards are clear. */
        gi.turn += 100;
        assert(muse_reply_pop_should_open(&gs, &gi, &clear));
    }

    /* Streaming from short (<=90) while blocked does NOT burn the turn;
     * when it later crosses >90 while blocked, that burns the turn. */
    {
        muse_reply_pop_state_t ss = {0};
        muse_reply_pop_guards_t busy = home_clear();
        busy.in_call = true;
        muse_reply_pop_input_t si = { .turn = 50, .epoch = 0, .display_len = 40, .available = true };
        assert(!muse_reply_pop_should_open(&ss, &si, &busy));
        assert(!ss.has_seen);
        busy.in_call = false;
        si.display_len = 95;
        assert(muse_reply_pop_should_open(&ss, &si, &busy));
    }

    /* NULL argument guards. */
    assert(!muse_reply_pop_should_open(NULL, &in, &g));
    assert(!muse_reply_pop_should_open(&st, NULL, &g));
    assert(!muse_reply_pop_should_open(&st, &in, NULL));

    return 0;
}
""")

    def test_review_snapshot_turn_and_length(self):
        self._build_and_run(r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "muse_review.h"

/* Minimal fakes for muse_review.c */
typedef void *SemaphoreHandle_t;
static int s_fake_lock;
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &s_fake_lock; }
int xSemaphoreTake(SemaphoreHandle_t h, unsigned t) { (void)h; (void)t; return 1; }
int xSemaphoreGive(SemaphoreHandle_t h) { (void)h; return 1; }
void *heap_caps_malloc(size_t n, uint32_t caps) { (void)caps; return malloc(n); }
int muse_chat_caption_page(const char *s, int page, char *out, size_t cap) {
    (void)page;
    if (out && cap) strlcpy(out, s, cap);
    return 1;
}

int main(void) {
    muse_review_snapshot_t snap;
    assert(muse_review_init() == ESP_OK);

    muse_review_snapshot(NULL, 0, &snap);
    assert(!snap.available && snap.turn == 0 && snap.length == 0);

    uint32_t t1 = muse_review_turn();
    muse_review_store_reply(t1, "m1", "hello", false);
    muse_review_snapshot(NULL, 0, &snap);
    assert(snap.available && snap.turn == t1 && snap.length == 5);

    /* Joining a second message in the same turn adds "\n\n" + text. */
    muse_review_store_reply(t1, "m2", "world!", false);
    muse_review_snapshot(NULL, 0, &snap);
    assert(snap.available && snap.turn == t1 && snap.length == 5 + 2 + 6);

    /* Dropping the first message shrinks length to "world!" (6). */
    muse_review_drop("m1");
    muse_review_snapshot(NULL, 0, &snap);
    assert(snap.available && snap.turn == t1 && snap.length == 6);

    /* Dropping the last message clears length and turn. */
    muse_review_drop("m2");
    muse_review_snapshot(NULL, 0, &snap);
    assert(!snap.available && snap.turn == 0 && snap.length == 0);

    /* 90 vs 91 byte threshold + UTF-8 truncation boundary keeps exact length. */
    char buf[120];
    memset(buf, 'a', 90);
    buf[90] = '\0';
    uint32_t t2 = muse_review_turn();
    muse_review_store(t2, buf);
    muse_review_snapshot(NULL, 0, &snap);
    assert(snap.available && snap.turn == t2 && snap.length == 90);

    muse_review_store(t2, "b"); /* 90 + 2 + 1 = 93 */
    muse_review_snapshot(NULL, 0, &snap);
    assert(snap.available && snap.turn == t2 && snap.length == 93);

    /* Forget clears length, turn, availability, and advances epoch. */
    uint32_t old_epoch = snap.epoch;
    muse_review_forget();
    muse_review_snapshot(NULL, 0, &snap);
    assert(!snap.available && snap.turn == 0 && snap.length == 0 && snap.epoch > old_epoch);

    /* Truncated UTF-8 character at MUSE_REVIEW_CAP reports stripped length. */
    static char large[MUSE_REVIEW_CAP + 8];
    memset(large, 'z', MUSE_REVIEW_CAP - 2);
    strcpy(large + MUSE_REVIEW_CAP - 2, "\xe7\x95\x8c"); /* 3-byte UTF-8 */
    uint32_t t3 = muse_review_turn();
    muse_review_store(t3, large);
    muse_review_snapshot(NULL, 0, &snap);
    assert(snap.shortened && snap.turn == t3 && snap.length == MUSE_REVIEW_CAP - 2);

    return 0;
}
""", sources=[MUSE / "muse_review.c", MUSE / "muse_text.c"],
        extra_flags=["-DCONFIG_MUSE_BOARD_SENSECAP_WATCHER=1"])

    def test_markdown_strip_threshold_decision(self):
        self._build_and_run(r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "muse_reply_pop.h"
#include "muse_text.h"

int main(void) {
    /* Raw length is > 90, but after markdown stripping it is <= 90 -> no pop. */
    char md_short[256] = "**Hello** [there](https://example.com/a/very/long/path/that/strips/away) today!";
    assert(strlen(md_short) < 256);
    muse_text_strip_markdown(md_short, 0);
    muse_text_to_caption(md_short, sizeof(md_short));
    size_t len_short = strlen(md_short);
    assert(len_short <= 90);

    muse_reply_pop_state_t st = {0};
    muse_reply_pop_guards_t g = { .on_home = true };
    muse_reply_pop_input_t in = { .turn = 1, .epoch = 0, .display_len = len_short, .available = true };
    assert(!muse_reply_pop_should_open(&st, &in, &g));
    assert(!st.has_seen);

    /* Display text of exactly 91 bytes after markdown stripping -> pops. */
    char md_long[256];
    strcpy(md_long, "**");
    memset(md_long + 2, 'a', 91);
    strcpy(md_long + 93, "**");
    muse_text_strip_markdown(md_long, 0);
    muse_text_to_caption(md_long, sizeof(md_long));
    assert(strlen(md_long) == 91);
    in.display_len = strlen(md_long);
    assert(muse_reply_pop_should_open(&st, &in, &g));
    return 0;
}
""", sources=[MUSE / "muse_text.c"])

    def test_montserrat_18_proportional_caption_wrap_and_paging(self):
        self._build_and_run(r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "muse_chat.h"
#include "muse_chat_priv.h"
#include "muse_state.h"

/* Minimal muse_state_page stub matching muse_ui.c:5032 byte cap & 3-line ANSWER_HEARD. */
static int s_cols, s_lines;
void muse_state_page(const char *text, int *cols, int *lines) {
    (void)text;
    *cols = s_cols;
    *lines = s_lines;
}

/* Representative Montserrat 18 proportional advance widths (px). */
static int mont18_px(uint32_t letter, uint32_t next) {
    (void)next;
    if (letter == ' ') return 5;
    if (letter == 'i' || letter == 'l' || letter == '!' || letter == '.' || letter == ',' || letter == ':') return 5;
    if (letter == 't' || letter == 'f' || letter == 'r' || letter == 'j') return 7;
    if (letter == 'W' || letter == 'M') return 17;
    if (letter == 'm' || letter == 'w') return 16;
    if (letter >= 'A' && letter <= 'Z') return 13;
    return 10;
}

static int line_px(const char *line) {
    int total = 0;
    for (const char *p = line; *p; p++) total += mont18_px((unsigned char)*p, 0);
    return total;
}

int main(void) {
    const int box_w = 255; /* (256 / 17) * 17 in ANSWER_HEARD with Montserrat 18 */
    s_lines = 3;
    s_cols = 256 * 2 / 3 / s_lines - 1; /* matches muse_ui.c:5032 */
    muse_chat_set_caption_px(box_w, mont18_px);

    /* Wide letters ('M', 'W') must wrap well below unscii's column count so nothing clips. */
    const char *wide = "MMMMMWWWWW MMMMMWWWWW MMMMMWWWWW MMMMMWWWWW";
    char out[256];
    assert(muse_chat_caption_at(wide, 0, out, sizeof(out)));
    for (char *ln = strtok(out, "\n"); ln; ln = strtok(NULL, "\n")) {
        assert(line_px(ln) <= box_w);
    }

    /* Narrow letters ('i', 'l') pack more chars than 16 while staying <= box_w and byte cap. */
    const char *narrow = "iiiillll iiiillll iiiillll iiiillll iiiillll";
    assert(muse_chat_caption_at(narrow, 0, out, sizeof(out)));
    char *first = strtok(out, "\n");
    assert(first && strlen(first) > 16);
    assert(line_px(first) <= box_w);

    /* A realistic 88-char reply wraps onto clean pixel-safe lines with 1-line page overlap. */
    const char *reply = "Got your voice note! Everything looks good on this end and I saved the update for later.";
    assert(strlen(reply) <= 90);
    char p0[256], p1[256];
    assert(muse_chat_caption_at(reply, 0, p0, sizeof(p0)));
    size_t lines_p0 = 1;
    for (const char *q = p0; *q; q++) if (*q == '\n') lines_p0++;
    assert(lines_p0 <= (size_t)s_lines);
    char copy0[256];
    strcpy(copy0, p0);
    char *last_p0 = NULL;
    for (char *ln = strtok(copy0, "\n"); ln; ln = strtok(NULL, "\n")) {
        assert(line_px(ln) <= box_w);
        last_p0 = ln;
    }
    assert(muse_chat_caption_at(reply, strlen(reply) - 1, p1, sizeof(p1)));
    assert(strncmp(p1, last_p0, strlen(last_p0)) == 0); /* overlap preserves reading flow */
    for (char *ln = strtok(p1, "\n"); ln; ln = strtok(NULL, "\n")) {
        assert(line_px(ln) <= box_w);
    }

    /* Reset global state. */
    muse_chat_set_caption_px(0, NULL);
    return 0;
}
""", sources=[MUSE / "muse_chat_text.c", MUSE / "muse_text.c"])


if __name__ == "__main__":
    unittest.main()
