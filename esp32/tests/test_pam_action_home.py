# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Host tests for Wave Charm action-button single-press go-home policy and wiring."""

import os
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"


class PamActionHomeTest(unittest.TestCase):
    def _build_and_run(self, c_src: str):
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            harness = stage / "harness.c"
            harness.write_text(c_src)
            exe = stage / "harness"
            cc = shlex.split(os.environ.get("CC", "cc"))
            cmd = cc + [
                "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                "-I", str(MUSE),
                str(harness),
                "-o", str(exe),
            ]
            build = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_pure_policy_truth_table(self):
        self._build_and_run(r"""
#include <assert.h>
#include <stddef.h>
#include "muse_action_home.h"

static muse_home_view_t home_view(void) {
    return (muse_home_view_t){
        .tile_is_face = true,
        .options_open = false,
        .image_shown = false,
        .menu_open = false,
        .app_covering = false,
    };
}

static muse_action_home_in_t off_home_tap(void) {
    return (muse_action_home_in_t){
        .off_home = true,
        .is_tap = true,
        .in_call = false,
        .recording = false,
        .locked = false,
        .asleep = false,
        .wake_press = false,
        .touch_tap = false,
    };
}

int main(void) {
    /* Screen classification */
    muse_home_view_t v = home_view();
    assert(muse_action_home_is_home(&v));
    assert(muse_action_home_is_home(NULL));

    /* Each off-home condition classifies as NOT home */
    for (int i = 0; i < 5; i++) {
        muse_home_view_t ov = home_view();
        if (i == 0) ov.tile_is_face = false; /* Work Status / Latest Reply / Settings / Calc / Currency */
        if (i == 1) ov.options_open = true;  /* option picker overlay */
        if (i == 2) ov.image_shown = true;   /* drawn image overlay */
        if (i == 3) ov.menu_open = true;     /* non-touch button menu */
        if (i == 4) ov.app_covering = true;  /* WASM app view */
        assert(!muse_action_home_is_home(&ov));
    }

    /* Core decision */
    muse_action_home_in_t in = off_home_tap();
    assert(muse_action_home_should_go_home(&in));
    assert(!muse_action_home_should_go_home(NULL));

    /* Home single-press: must NOT trigger go-home (starts call instead) */
    in = off_home_tap();
    in.off_home = false;
    assert(!muse_action_home_should_go_home(&in));

    /* Long-press (>= HOLD_MS) home and off-home: must NOT trigger go-home (records note) */
    in = off_home_tap();
    in.is_tap = false;
    assert(!muse_action_home_should_go_home(&in));
    in.off_home = false;
    assert(!muse_action_home_should_go_home(&in));

    /* Every guard independently blocks go-home */
    for (int g = 0; g < 6; g++) {
        muse_action_home_in_t gi = off_home_tap();
        if (g == 0) gi.in_call = true;
        if (g == 1) gi.recording = true;
        if (g == 2) gi.locked = true;
        if (g == 3) gi.asleep = true;
        if (g == 4) gi.wake_press = true;
        if (g == 5) gi.touch_tap = true;
        assert(!muse_action_home_should_go_home(&gi));
    }

    return 0;
}
""")

    def test_end_to_end_button_screen_and_guard_matrix(self):
        self._build_and_run(r"""
#include <assert.h>
#include <stdbool.h>
#include "muse_action_home.h"

typedef enum {
    SCR_HOME,
    SCR_HOME_CAPTION_OVERLAY,
    SCR_WORK_STATUS,
    SCR_LATEST_REPLY,
    SCR_FULLSCREEN_REPLY_POP,
    SCR_SETTINGS_HONEYCOMB,
    SCR_SETTINGS_SUBPAGE,
    SCR_APP_CALCULATOR,
    SCR_APP_CURRENCY,
    SCR_IMAGE_OVERLAY,
    SCR_OPTIONS_OVERLAY,
} screen_t;

typedef enum {
    OUT_START_CALL,
    OUT_GO_HOME,
    OUT_RECORD_NOTE,
    OUT_TOO_SHORT_HINT,
    OUT_HANGUP,
    OUT_STOP_RECORDING,
    OUT_PASSCODE_KEYPAD,
    OUT_WAKE_ONLY,
    OUT_HAPPY_BOUNCE,
} outcome_t;

typedef struct {
    screen_t screen;
    bool long_press;
    bool call_ready;
    bool in_call;
    bool recording;
    bool locked;
    bool asleep;
    bool touch_tap;
    bool interrupted_reply; /* Site 2 in muse_voice.c */
} sim_in_t;

static muse_home_view_t view_for(screen_t s) {
    muse_home_view_t v = { .tile_is_face = true };
    switch (s) {
    case SCR_HOME:
    case SCR_HOME_CAPTION_OVERLAY: /* lives directly on s_face */
        break;
    case SCR_WORK_STATUS:
    case SCR_LATEST_REPLY:
    case SCR_FULLSCREEN_REPLY_POP: /* switches tileview to Latest Reply */
    case SCR_SETTINGS_HONEYCOMB:
    case SCR_SETTINGS_SUBPAGE:
    case SCR_APP_CALCULATOR:       /* subpage inside Settings tile */
    case SCR_APP_CURRENCY:         /* subpage inside Settings tile */
        v.tile_is_face = false;
        break;
    case SCR_IMAGE_OVERLAY:
        v.image_shown = true;
        break;
    case SCR_OPTIONS_OVERLAY:
        v.options_open = true;
        break;
    }
    return v;
}

/* Mirrors muse_input.c (talk_input + post) -> muse_voice.c (call_input / record / Sites 1 & 2). */
static outcome_t dispatch(const sim_in_t *s) {
    /* muse_input.c talk_input(): passcode lock */
    if (s->locked) return OUT_PASSCODE_KEYPAD;

    /* muse_input.c talk_input(): sleep wake */
    bool wake = s->asleep;
    bool off_home = false;
    if (!wake) {
        muse_home_view_t v = view_for(s->screen);
        off_home = !muse_action_home_is_home(&v);
    }

    /* muse_voice.c run_call() -> call_input(): active or connecting call */
    if (s->in_call) return OUT_HANGUP;

    /* muse_voice.c record(): active voice note capture */
    if (s->recording) return OUT_STOP_RECORDING;

    /* muse_voice.c waking press gate */
    if (wake) return s->long_press ? OUT_RECORD_NOTE : OUT_WAKE_ONLY;

    /* Long-press (>= 250 ms) passes hold_gate -> records note everywhere */
    if (s->long_press) return OUT_RECORD_NOTE;

    /* Short press (< 250 ms) -> Site 1 (!hold_gate) or Site 2 (interrupted reply) */
    if (!s->interrupted_reply && s->touch_tap) return OUT_HAPPY_BOUNCE;

    muse_action_home_in_t in = {
        .off_home = off_home,
        .is_tap = true,
        .in_call = s->in_call,
        .recording = s->recording,
        .locked = s->locked,
        .asleep = s->asleep,
        .wake_press = wake,
        .touch_tap = false,
    };
    if (muse_action_home_should_go_home(&in)) return OUT_GO_HOME;
    if (s->call_ready) return OUT_START_CALL;
    return OUT_TOO_SHORT_HINT;
}

int main(void) {
    /* 1. Home (and caption overlay over home): single-press starts call; offline falls through to hint */
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .call_ready = true }) == OUT_START_CALL);
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .call_ready = false }) == OUT_TOO_SHORT_HINT);
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME_CAPTION_OVERLAY, .call_ready = true }) == OUT_START_CALL);

    /* 2. Every off-home screen class: single-press goes home, NO call start (even online or offline) */
    const screen_t off_screens[] = {
        SCR_WORK_STATUS,
        SCR_LATEST_REPLY,
        SCR_FULLSCREEN_REPLY_POP,
        SCR_SETTINGS_HONEYCOMB,
        SCR_SETTINGS_SUBPAGE,
        SCR_APP_CALCULATOR,
        SCR_APP_CURRENCY,
        SCR_IMAGE_OVERLAY,
        SCR_OPTIONS_OVERLAY,
    };
    const int n_off = (int)(sizeof(off_screens) / sizeof(off_screens[0]));
    for (int i = 0; i < n_off; i++) {
        assert(dispatch(&(sim_in_t){ .screen = off_screens[i], .call_ready = true }) == OUT_GO_HOME);
        assert(dispatch(&(sim_in_t){ .screen = off_screens[i], .call_ready = false }) == OUT_GO_HOME);
        /* Site 2: interrupted reply short press off-home also goes home, never starts a call */
        assert(dispatch(&(sim_in_t){ .screen = off_screens[i], .call_ready = true, .interrupted_reply = true }) == OUT_GO_HOME);
        /* Long-press off-home still records voice note */
        assert(dispatch(&(sim_in_t){ .screen = off_screens[i], .long_press = true, .call_ready = true }) == OUT_RECORD_NOTE);
    }

    /* 3. Interrupted reply short press on Home still starts call */
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .call_ready = true, .interrupted_reply = true }) == OUT_START_CALL);

    /* 4. Long-press on Home records voice note */
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .long_press = true, .call_ready = true }) == OUT_RECORD_NOTE);

    /* 5. Guards: active call, recording, passcode lock, sleep wake, touch tap */
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .in_call = true, .call_ready = true }) == OUT_HANGUP);
    assert(dispatch(&(sim_in_t){ .screen = SCR_SETTINGS_HONEYCOMB, .in_call = true, .call_ready = true }) == OUT_HANGUP);
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .recording = true }) == OUT_STOP_RECORDING);
    assert(dispatch(&(sim_in_t){ .screen = SCR_APP_CALCULATOR, .recording = true }) == OUT_STOP_RECORDING);
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .locked = true, .call_ready = true }) == OUT_PASSCODE_KEYPAD);
    assert(dispatch(&(sim_in_t){ .screen = SCR_WORK_STATUS, .locked = true, .call_ready = true }) == OUT_PASSCODE_KEYPAD);
    assert(dispatch(&(sim_in_t){ .screen = SCR_SETTINGS_SUBPAGE, .locked = true, .asleep = true }) == OUT_PASSCODE_KEYPAD);
    assert(dispatch(&(sim_in_t){ .screen = SCR_SETTINGS_HONEYCOMB, .asleep = true, .call_ready = true }) == OUT_WAKE_ONLY);
    assert(dispatch(&(sim_in_t){ .screen = SCR_LATEST_REPLY, .asleep = true, .long_press = true }) == OUT_RECORD_NOTE);
    assert(dispatch(&(sim_in_t){ .screen = SCR_HOME, .touch_tap = true, .call_ready = true }) == OUT_HAPPY_BOUNCE);

    return 0;
}
""")

    def test_kconfig_profile_and_wiring(self):
        kconfig = (MUSE / "Kconfig").read_text()
        self.assertIn("config MUSE_PAM_ACTION_HOME", kconfig)
        block = kconfig.split("config MUSE_PAM_ACTION_HOME", 1)[1].split("config ", 1)[0]
        self.assertIn("depends on MUSE_BOARD_WAVESHARE_S3_175C && MUSE_REALTIME_VOICE", block)
        self.assertIn("depends on !MUSE_GADGET_BLE_AUDIO && !MUSE_UI_FREEINK", block)
        self.assertIn("default n", block)

        pam_cfg = (ROOT / "devices" / "sdkconfig.pam-puck").read_text()
        self.assertIn("CONFIG_MUSE_PAM_ACTION_HOME=y", pam_cfg)

        muse_input_h = (MUSE / "muse_input.h").read_text()
        self.assertIn("#if CONFIG_MUSE_PAM_ACTION_HOME\n    bool off_home;", muse_input_h)

        muse_input_c = (MUSE / "muse_input.c").read_text()
        self.assertIn("ev.off_home = type == MUSE_PTT_DOWN && !wake && !muse_ui_on_home();", muse_input_c)

        muse_voice_c = (MUSE / "muse_voice.c").read_text()
        self.assertEqual(muse_voice_c.count("muse_action_home_should_go_home("), 2)
        self.assertEqual(muse_voice_c.count("muse_ui_request_home();"), 2)
        # Ensure our action-home checks precede run_call(false, 0) in both tap sites.
        self.assertLess(
            muse_voice_c.index("muse_action_home_should_go_home("),
            muse_voice_c.index("run_call(false, 0);", muse_voice_c.index("if (!hold_gate(buzz))")),
        )

        muse_ui_c = (MUSE / "muse_ui.c").read_text()
        self.assertIn("handle_home_request();", muse_ui_c)
        self.assertIn("image_hide_locked();", muse_ui_c)
        self.assertIn("muse_options_ui_close();", muse_ui_c)
        self.assertIn("muse_settings_ui_go_home();", muse_ui_c)
        self.assertIn("muse_ui_show_face();", muse_ui_c)
        self.assertIn("work_status_sync_active(NULL);", muse_ui_c)
        self.assertIn("if (muse_passcode_ui_covering() || muse_passcode_ui_locked_face())", muse_ui_c)

        muse_options_c = (MUSE / "muse_options_ui.c").read_text()
        self.assertIn("void muse_options_ui_close(void)", muse_options_c)

        # Power / aux button handler must remain untouched.
        git_diff = subprocess.run(
            ["git", "diff", "esp32/components/muse/muse_input.c"],
            cwd=ROOT.parent,
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        self.assertNotIn("aux_button", git_diff)
        self.assertNotIn("aux_key", git_diff)


if __name__ == "__main__":
    unittest.main()
