# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Compile the pure done-card logic (muse_done_card.h) and check its seams."""

import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components/muse"

HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include "muse_done_card.h"

static muse_done_card_t card(const char *type, const char *m, const char *s) {
    muse_done_card_t c;
    assert(muse_done_card_parse(type, m, s, &c) == MUSE_DONE_OK);
    return c;
}
static muse_done_err_t parse(const char *t, const char *m, const char *s) {
    muse_done_card_t c;
    return muse_done_card_parse(t, m, s, &c);
}
static const muse_done_guards_t FREE = {0};

int main(void) {
    /* validation */
    assert(parse("bogus", "x", "") == MUSE_DONE_BAD_TYPE);
    assert(parse(NULL, "x", "") == MUSE_DONE_BAD_TYPE);
    assert(parse("done", "", "") == MUSE_DONE_BAD_MAIN);
    assert(parse("done", NULL, "") == MUSE_DONE_BAD_MAIN);
    assert(parse("done", "123456789012345678901234", "") == MUSE_DONE_OK);      /* 24 */
    assert(parse("done", "1234567890123456789012345", "") == MUSE_DONE_BAD_MAIN); /* 25 */
    assert(parse("done", "\xe2\x82\xb9" "500", "") == MUSE_DONE_BAD_MAIN);       /* rupee */
    assert(parse("done", "\xe2\x88\x92" "500", "") == MUSE_DONE_BAD_MAIN);       /* typographic minus */
    assert(parse("done", "\xf0\x9f\x98\x80", "") == MUSE_DONE_BAD_MAIN);         /* emoji */
    assert(parse("done", "a\nb", "") == MUSE_DONE_BAD_MAIN);
    assert(parse("done", "a\x7f", "") == MUSE_DONE_BAD_MAIN);
    assert(parse("done", "a\xc2\xb7" "b", "") == MUSE_DONE_BAD_MAIN);            /* no mapping in main */
    assert(parse("done", "-INR 500", NULL) == MUSE_DONE_OK);
    assert(parse("done", "x", "1234567890123456789012345678901234567890") == MUSE_DONE_OK);  /* 40 */
    assert(parse("done", "x", "12345678901234567890123456789012345678901") == MUSE_DONE_BAD_SUBLINE);
    assert(parse("done", "x", "caf\xc3\xa9") == MUSE_DONE_BAD_SUBLINE);
    assert(parse("done", "x", "a\tb") == MUSE_DONE_BAD_SUBLINE);
    muse_done_card_t c = card("money_out", "x", "UPI \xc2\xb7 Zomato \xe2\x80\x94 ok");
    assert(!strcmp(c.subline, "UPI | Zomato - ok") && c.type == MUSE_DONE_MONEY_OUT);
    /* 40 mapped characters fit although the UTF-8 is longer */
    char forty[128] = "";
    for (int i = 0; i < 20; i++) strcat(forty, "a\xc2\xb7");
    assert(parse("done", "x", forty) == MUSE_DONE_OK);
    muse_done_card_t keep = card("done", "keep", "");
    assert(parse("nope", "x", "") != MUSE_DONE_OK && !strcmp(keep.main, "keep"));
    for (int t = 0; t < MUSE_DONE_TYPES; t++) assert(parse(MUSE_DONE_STYLE[t].name, "x", "") == MUSE_DONE_OK);

    /* show 4000 ms, then hide */
    muse_done_ctl_t k = {0};
    muse_done_card_t a = card("done", "A", ""), b = card("failed", "B", "");
    assert(muse_done_tick(&k, &FREE, 0) == MUSE_DONE_NONE);
    muse_done_receive(&k, &a, 1000);
    assert(muse_done_tick(&k, &FREE, 1000) == MUSE_DONE_SHOW && !strcmp(k.next.main, "A"));
    assert(muse_done_tick(&k, &FREE, 4999) == MUSE_DONE_NONE && k.showing);
    assert(muse_done_tick(&k, &FREE, 5000) == MUSE_DONE_HIDE && !k.showing);
    assert(muse_done_tick(&k, &FREE, 5001) == MUSE_DONE_NONE);

    /* a newer card replaces the showing one and restarts the timer */
    muse_done_receive(&k, &a, 10000);
    assert(muse_done_tick(&k, &FREE, 10000) == MUSE_DONE_SHOW);
    muse_done_receive(&k, &b, 13000);
    assert(muse_done_tick(&k, &FREE, 13000) == MUSE_DONE_SHOW && !strcmp(k.next.main, "B"));
    assert(muse_done_tick(&k, &FREE, 16999) == MUSE_DONE_NONE);
    assert(muse_done_tick(&k, &FREE, 17000) == MUSE_DONE_HIDE);

    /* tap dismisses: the overlay goes and no later HIDE fires */
    muse_done_receive(&k, &a, 20000);
    muse_done_tick(&k, &FREE, 20000);
    muse_done_dismiss(&k);
    assert(!k.showing && muse_done_tick(&k, &FREE, 25000) == MUSE_DONE_NONE);

    /* each suppress state queues the latest card only, shown when free */
    muse_done_guards_t blocks[5] = { {.in_call = 1}, {.recording = 1}, {.locked = 1}, {.asleep = 1},
                                     {.screen_ineligible = 1} };
    for (int i = 0; i < 5; i++) {
        muse_done_ctl_t q = {0};
        muse_done_receive(&q, &a, 100000);
        assert(muse_done_tick(&q, &blocks[i], 100010) == MUSE_DONE_NONE && !q.showing && q.pending);
        muse_done_receive(&q, &b, 100500);    /* newer replaces: max 1 */
        assert(muse_done_tick(&q, &blocks[i], 101000) == MUSE_DONE_NONE);
        assert(muse_done_tick(&q, &FREE, 150000) == MUSE_DONE_SHOW && !strcmp(q.next.main, "B"));
        assert(!q.pending);
        /* a block that starts under a showing card takes it down, and it is not re-queued */
        assert(muse_done_tick(&q, &blocks[i], 150100) == MUSE_DONE_HIDE);
        assert(muse_done_tick(&q, &FREE, 150200) == MUSE_DONE_NONE);
    }

    /* 60 s expiry from receipt */
    muse_done_ctl_t e = {0};
    muse_done_receive(&e, &a, 1000);
    assert(muse_done_tick(&e, &blocks[0], 61000) == MUSE_DONE_NONE && e.pending);
    assert(muse_done_tick(&e, &FREE, 61001) == MUSE_DONE_NONE && !e.pending && !e.showing);
    muse_done_receive(&e, &a, 1000);
    assert(muse_done_tick(&e, &FREE, 61000) == MUSE_DONE_SHOW);       /* exactly 60 s: still shown */
    /* clock wrap */
    muse_done_receive(&e, &a, 0xFFFFFF00u);
    assert(muse_done_tick(&e, &FREE, 0x100u) == MUSE_DONE_SHOW);
    muse_done_forget(&e);
    assert(!e.showing && !e.pending);

    /* sound per type: notes, mute */
    assert(muse_done_note_due(MUSE_DONE_MONEY_IN, 0, 0, false) == 0);
    assert(muse_done_note_due(MUSE_DONE_MONEY_IN, 1, 89, false) == -1);
    assert(muse_done_note_due(MUSE_DONE_MONEY_IN, 1, 90, false) == 1);
    assert(MUSE_DONE_STYLE[MUSE_DONE_MONEY_IN].note[1].hz > MUSE_DONE_STYLE[MUSE_DONE_MONEY_IN].note[0].hz);
    assert(muse_done_note_due(MUSE_DONE_REMINDER_SET, 1, 90, false) == 1);
    const int single[] = { MUSE_DONE_MONEY_OUT, MUSE_DONE_MESSAGE_SENT, MUSE_DONE_DONE, MUSE_DONE_FAILED };
    for (int i = 0; i < 4; i++) {
        assert(muse_done_note_due(single[i], 0, 0, false) == 0);
        assert(muse_done_note_due(single[i], 1, 500, false) == -1);
        assert(MUSE_DONE_STYLE[single[i]].note[0].ms == 180);
    }
    assert(MUSE_DONE_STYLE[MUSE_DONE_MONEY_OUT].note[0].hz < 200 && MUSE_DONE_STYLE[MUSE_DONE_FAILED].note[0].hz < 200);
    for (int t = 0; t < MUSE_DONE_TYPES; t++) assert(muse_done_note_due(t, 0, 1000, true) == -1);
    /* the headline subset font: A-Z a-z 0-9 space + - . , : ' only */
    assert(muse_done_text_in_subset("-INR 500") && muse_done_text_in_subset("+INR 1,000"));
    assert(muse_done_text_in_subset("Sameer") && muse_done_text_in_subset("09:00") && muse_done_text_in_subset("It's 5.5"));
    assert(muse_done_text_in_subset(""));
    const char *outside = "!\"#$%&()*/;<=>?@[\\]^_`{|}~\x7f";
    for (const char *p = outside; *p; p++) {
        char one[2] = { *p, 0 };
        assert(!muse_done_text_in_subset(one));
    }
    assert(!muse_done_text_in_subset("a|b") && !muse_done_text_in_subset("INR 5$"));
    puts("ok");
    return 0;
}
'''


class DoneCardTest(unittest.TestCase):
    def test_logic(self):
        with tempfile.TemporaryDirectory() as name:
            src = Path(name) / "h.c"
            src.write_text(HARNESS)
            exe = Path(name) / "h"
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Werror",
                            *sanitizer_flags(),
                            f"-I{MUSE}", str(src), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertEqual(out.stdout.strip(), "ok")

    def test_card_never_touches_replies(self):
        for f in ("muse_done_card.c", "muse_done_card.h", "muse_done_card_ui.h"):
            text = (MUSE / f).read_text()
            for banned in ("latest_reply", "muse_review", "muse_chat", "silent_status"):
                self.assertNotIn(banned, text, f)

    def test_handler_is_typed_only(self):
        app = (ROOT / "main/app.c").read_text()
        start = app.index('if (strcmp(command, "pam.done_card")')
        handler = app[start:app.index("#endif", start)]
        self.assertIn("muse_done_card_receive", handler)
        for banned in ("reply", "muse_chat", "review"):
            self.assertNotIn(banned, handler)

    def test_include_not_nested_in_work_status_guard(self):
        """The done-card include and uses need only CONFIG_MUSE_PAM_DONE_CARD: done-card on with work-status off builds."""
        for rel in ("main/app.c", "components/muse/muse_ui.c", "components/muse/muse_app.c"):
            stack = []
            found = 0
            for line in (ROOT / rel).read_text().splitlines():
                t = line.strip()
                if t.startswith(("#if", "#ifdef", "#ifndef")):
                    stack.append(t)
                elif t.startswith("#endif"):
                    stack.pop()
                elif t.startswith("#else") or t.startswith("#elif"):
                    stack[-1] = t
                if "muse_done_card_" in t and not t.startswith(("//", "*", "/*")):
                    found += 1
                    for cond in stack:
                        self.assertNotIn("WORK_STATUS", cond, f"{rel}: {t}")
                    self.assertTrue(any("CONFIG_MUSE_PAM_DONE_CARD" in c for c in stack), f"{rel}: {t}")
            self.assertGreaterEqual(found, 1, rel)

    def test_headline_font_ladder(self):
        src = (MUSE / "muse_done_card.c").read_text()
        cmake = (MUSE / "CMakeLists.txt").read_text()
        self.assertIn("LV_LABEL_LONG_MODE_DOTS", src)
        self.assertNotRegex(src, r"LV_LABEL_LONG_MODE_DOT\b")
        for px in (56, 44, 36):
            self.assertIn(f"&muse_font_done_{px}", src)
            self.assertIn(f"fonts/muse_font_done_{px}.c", cmake)
            font = (MUSE / f"fonts/muse_font_done_{px}.c").read_text()
            self.assertIn(f"const lv_font_t muse_font_done_{px}", font)
            self.assertIn(".bpp = 2", font)
        self.assertIn("muse_done_text_in_subset", src)

    def test_registered_only_when_enabled(self):
        text = (ROOT / "main/noise_control.cpp").read_text()
        i = text.index('"pam.done_card"')
        self.assertIn("#if CONFIG_MUSE_PAM_DONE_CARD", text[i - 900:i])

    def test_status_pull_and_update_do_not_create_card_or_visible_reply(self):
        status = (MUSE / "muse_work_status.c").read_text()
        model = status[status.index("#define WORK_MAX"):status.index("static lv_obj_t *label")]
        self.assertIn("muse_chat_silent_status_turn(WORK_PULL_MESSAGE)", model)
        self.assertNotIn("muse_done_card_", model)
        app = (ROOT / "main/app.c").read_text()
        start = app.index('if (strcmp(command, "pam.work_status")')
        handler = app[start:app.index("#endif", start)]
        self.assertIn("muse_work_status_receive", handler)
        self.assertNotIn("muse_done_card_", handler)
        self.assertIn("return result;", handler)
        session = (MUSE / "muse_chat_session.cpp").read_text()
        self.assertIn("return t.text && !t.silent_status;", session)

    def test_done_card_enables_tone_without_capability_registry(self):
        config = (MUSE / "Kconfig").read_text()
        start = config.index("config MUSE_PAM_DONE_CARD")
        self.assertIn("select MUSE_APP_TONE", config[start:config.index("config MUSE_APP_TONE", start)])
        voice = (MUSE / "muse_voice.c").read_text()
        for marker in ("static void play_tone(void)", "bool muse_voice_request_tone("):
            pos = voice.index(marker)
            self.assertIn("CONFIG_MUSE_APP_TONE", voice[voice.rfind("#if CONFIG_CAPABILITIES_REGISTRY", 0, pos):pos])
        card = (MUSE / "muse_done_card.c").read_text()
        self.assertIn("muse_voice_request_tone(n->hz, n->ms, 100)", card)
        hide = card[card.index("} else if (act == MUSE_DONE_HIDE)"):]
        self.assertIn("muse_voice_stop_tone()", hide)


if __name__ == "__main__":
    unittest.main()
