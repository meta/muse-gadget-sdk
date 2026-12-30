# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Host tests for Wave Charm manual PIN lock (CONFIG_MUSE_PAM_PIN_LOCK)."""

import os
import re
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REPO = ROOT.parent
MUSE = ROOT / "components" / "muse"
LINK_SETUP = REPO / "xplat" / "mg_link_setup"


class PamPinLockTest(unittest.TestCase):
    def _build_and_run(self, c_src: str, extra_sources=None, extra_includes=None):
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            harness = stage / "harness.c"
            harness.write_text(c_src)
            exe = stage / "harness"
            cc = shlex.split(os.environ.get("CC", "cc"))
            inc = ["-I", str(MUSE)]
            for d in extra_includes or []:
                inc += ["-I", str(d)]
            cmd = cc + [
                "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                *inc,
                str(harness),
                *(str(s) for s in (extra_sources or [])),
                "-lm", "-o", str(exe),
            ]
            build = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_manual_mode_never_auto_locks_and_persists_locked_state(self):
        self._build_and_run(
            r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "mgls_crypto.h"
#include "muse_passcode_core.h"

static bool sha(const uint8_t *data, size_t len, uint8_t out[32])
{
    return mglsc_sha256(data, len, out) == 0;
}

int main(void)
{
    const uint8_t salt[MUSE_PASS_SALT_LEN] = {
        1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16
    };
    muse_pass_t p;
    muse_pass_rec_t stored;
    memset(&stored, 0, sizeof(stored));

    /* Initialize unlocked in manual mode and set a PIN. */
    muse_pass_init(&p, NULL, 0);
    muse_pass_set_lock(&p, MUSE_PASS_LOCK_MANUAL);
    assert(muse_pass_set(&p, "4829", salt, sha));
    assert(p.rec.on == 1);
    assert(p.rec.lock == MUSE_PASS_LOCK_MANUAL);
    assert(p.rec.locked == 0);
    assert(!p.locked);
    assert(p.dirty);
    stored = p.rec;
    p.dirty = false;

    /* Manual mode: screen-off, screen-on, idle (stays_on), press-in-dark NEVER lock. */
    assert(!muse_pass_screen_off(&p, 1000, false));
    assert(!p.locked);
    assert(!muse_pass_tick(&p, 1000 + 60 * 60 * 1000, 0, false, false));
    assert(!p.locked);
    assert(!muse_pass_press(&p, 1000 + 60 * 60 * 1000));
    assert(!p.locked);
    assert(!muse_pass_screen_on(&p, 1000 + 60 * 60 * 1000));
    assert(!p.locked);
    assert(!muse_pass_tick(&p, 9999999, 60 * 60 * 1000, true, false));
    assert(!p.locked);

    /* Reboot while unlocked -> STAYS UNLOCKED! */
    muse_pass_init(&p, &stored, 5000);
    assert(p.rec.on == 1);
    assert(p.rec.lock == MUSE_PASS_LOCK_MANUAL);
    assert(p.rec.locked == 0);
    assert(!p.locked);

    /* Manual lock_now() sets locked=1 and marks dirty for persistence. */
    muse_pass_lock_now(&p);
    assert(p.locked);
    assert(p.rec.locked == 1);
    assert(p.dirty);
    stored = p.rec;
    p.dirty = false;

    /* Reboot while locked -> STAYS LOCKED! */
    muse_pass_init(&p, &stored, 10000);
    assert(p.rec.on == 1);
    assert(p.rec.lock == MUSE_PASS_LOCK_MANUAL);
    assert(p.rec.locked == 1);
    assert(p.locked);

    /* Screen-off/on while locked stays locked. */
    muse_pass_screen_off(&p, 11000, false);
    assert(p.locked);
    muse_pass_screen_on(&p, 12000);
    assert(p.locked);

    /* Wrong tries persist & wait survives reboot. */
    int64_t t = 20000;
    for (int i = 0; i < 4; i++) {
        assert(muse_pass_check(&p, "0000", t, sha) == MUSE_PASS_WRONG);
        assert(p.locked);
    }
    assert(muse_pass_check(&p, "0000", t, sha) == MUSE_PASS_WAIT);
    assert(p.dirty);
    stored = p.rec;
    muse_pass_init(&p, &stored, t + 1000);
    assert(p.locked);
    assert(muse_pass_wait_left_ms(&p, t + 1000) == 30000);
    assert(muse_pass_check(&p, "4829", t + 2000, sha) == MUSE_PASS_WAITING);

    /* After wait expires, right PIN unlocks and clears locked+tries+wait_level. */
    assert(muse_pass_check(&p, "4829", t + 31000, sha) == MUSE_PASS_RIGHT);
    assert(!p.locked);
    assert(p.rec.locked == 0);
    assert(p.rec.tries == 0);
    assert(p.rec.wait_level == 0);
    assert(p.dirty);
    stored = p.rec;

    /* Reboot after unlock -> STAYS UNLOCKED! */
    muse_pass_init(&p, &stored, t + 40000);
    assert(!p.locked);

    /* Format 2 BLE record (SCREEN_OFF): still starts locked on reboot. */
    muse_pass_rec_t ble_rec = stored;
    ble_rec.format = MUSE_PASS_FORMAT_2;
    ble_rec.lock = MUSE_PASS_LOCK_SCREEN_OFF;
    ble_rec.locked = 0;
    muse_pass_init(&p, &ble_rec, 50000);
    assert(p.rec.format == MUSE_PASS_FORMAT);
    assert(p.rec.lock == MUSE_PASS_LOCK_SCREEN_OFF);
    assert(p.locked);

    /* Format 2 manual record: loads unlocked (old record had no locked bit). */
    muse_pass_rec_t old_manual = stored;
    old_manual.format = MUSE_PASS_FORMAT_2;
    old_manual.lock = MUSE_PASS_LOCK_MANUAL;
    old_manual.locked = 1; /* ignored for format 2 */
    muse_pass_init(&p, &old_manual, 60000);
    assert(p.rec.locked == 0);
    assert(!p.locked);

    /* Turning off clears on & locked. */
    muse_pass_turn_off(&p);
    assert(!p.rec.on && !p.rec.locked && !p.locked);
    assert(p.rec.lock == MUSE_PASS_LOCK_MANUAL);

    return 0;
}
""",
            extra_sources=[
                MUSE / "muse_passcode_core.c",
                LINK_SETUP / "src" / "crypto" / "mgls_crypto_builtin.c",
                LINK_SETUP / "src" / "crypto" / "mgls_uecc.c",
            ],
            extra_includes=[
                LINK_SETUP / "include",
                LINK_SETUP / "src" / "crypto",
            ],
        )

    def test_double_tap_gesture_timing_and_contexts(self):
        self._build_and_run(r"""
#include <assert.h>
#include "muse_double_tap_lock.h"

int main(void)
{
    muse_dt_t dt;
    muse_dt_except_t none = {0};

    /* 1. Second press at 299 ms, released < 250 ms -> LOCK */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 1000, &none));
    assert(muse_dt_tick(&dt, 1299) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_down(&dt, 1299) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_up(&dt, 1299 + 249) == MUSE_DT_ACT_LOCK);
    assert(dt.state == MUSE_DT_IDLE);

    /* 2. Exact boundary 300 ms -> still inside window, LOCK */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 1000, &none));
    assert(muse_dt_on_second_down(&dt, 1300) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_up(&dt, 1300 + 80) == MUSE_DT_ACT_LOCK);

    /* 3. Second press at 301 ms -> outside window, COMMIT_SINGLE */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 1000, &none));
    assert(muse_dt_tick(&dt, 1301) == MUSE_DT_ACT_COMMIT_SINGLE);
    assert(dt.state == MUSE_DT_IDLE);

    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 1000, &none));
    assert(muse_dt_on_second_down(&dt, 1301) == MUSE_DT_ACT_COMMIT_SINGLE);

    /* 4. Tap-hold: second press inside window held >= 250 ms -> HOLD_NOTE (voice note) */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 2000, &none));
    assert(muse_dt_on_second_down(&dt, 2100) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_tick(&dt, 2100 + 249) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_tick(&dt, 2100 + 250) == MUSE_DT_ACT_HOLD_NOTE);
    assert(dt.state == MUSE_DT_IDLE);

    /* Same via second_up at exactly 250 ms */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 2000, &none));
    assert(muse_dt_on_second_down(&dt, 2120) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_up(&dt, 2120 + 250) == MUSE_DT_ACT_HOLD_NOTE);

    /* 5. Triple tap: after LOCK fires, state resets to IDLE and locked exception blocks 3rd */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 3000, &none));
    assert(muse_dt_on_second_down(&dt, 3100) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_up(&dt, 3180) == MUSE_DT_ACT_LOCK);
    assert(muse_dt_on_second_down(&dt, 3250) == MUSE_DT_ACT_NONE);
    muse_dt_except_t locked = { .already_locked = true };
    assert(!muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 3300, &locked));

    /* 6. Asleep context: single commits wake-only, double locks, tap-hold records */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_ASLEEP, 4000, &none));
    assert(muse_dt_tick(&dt, 4301) == MUSE_DT_ACT_COMMIT_SINGLE);
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_ASLEEP, 4000, &none));
    assert(muse_dt_on_second_down(&dt, 4150) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_up(&dt, 4220) == MUSE_DT_ACT_LOCK);

    /* 7. In-call context: post-hangup quick second tap locks */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_IN_CALL, 5000, &none));
    assert(muse_dt_on_second_down(&dt, 5180) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_up(&dt, 5260) == MUSE_DT_ACT_LOCK);

    /* 8. Reply context: quick second tap locks instead of resuming */
    assert(muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_REPLY, 6000, &none));
    assert(muse_dt_on_second_down(&dt, 6200) == MUSE_DT_ACT_WAIT);
    assert(muse_dt_on_second_up(&dt, 6280) == MUSE_DT_ACT_LOCK);

    /* 9. All 5 exceptions independently reject arming */
    for (int i = 0; i < 5; i++) {
        muse_dt_except_t ex = {0};
        if (i == 0) ex.pairing_confirm = true;
        if (i == 1) ex.update_confirm = true;
        if (i == 2) ex.already_locked = true;
        if (i == 3) ex.recording = true;
        if (i == 4) ex.touch_tap = true;
        assert(!muse_dt_on_first_tap_release(&dt, MUSE_DT_CTX_NORMAL, 7000, &ex));
        assert(dt.state == MUSE_DT_IDLE);
    }

    return 0;
}
""")

    def test_wiring_geometry_and_no_pin_leaks(self):
        # Kconfig & sdkconfig.pam-puck
        kconfig = (MUSE / "Kconfig").read_text()
        self.assertIn("config MUSE_PAM_PIN_LOCK", kconfig)
        pam_cfg = (ROOT / "devices" / "sdkconfig.pam-puck").read_text()
        self.assertIn("CONFIG_MUSE_PAM_PIN_LOCK=y", pam_cfg)
        self.assertNotIn("CONFIG_MUSE_GADGET_BLE_AUDIO=y", pam_cfg)

        # HOME_UI must remain untouched (0 on pam-puck Wi-Fi build)
        home_ui = (MUSE / "muse_home_ui.h").read_text()
        self.assertNotIn("CONFIG_MUSE_PAM_PIN_LOCK", home_ui)

        # CMake decoupling: BLE keeps muse_passcode_ui.c, pam-puck gets muse_pam_pin_ui.c
        cmake = (MUSE / "CMakeLists.txt").read_text()
        self.assertIn("if(CONFIG_MUSE_GADGET_BLE_AUDIO OR CONFIG_MUSE_PAM_PIN_LOCK)", cmake)
        self.assertIn('list(APPEND srcs "muse_passcode_ui.c")', cmake)
        self.assertIn('list(APPEND srcs "muse_pam_pin_ui.c")', cmake)
        self.assertIn('list(APPEND srcs "muse_pam_keypad.c")', cmake)

        # Lock screen equal-height row geometry + shared keypad usage
        pin_ui = (MUSE / "muse_pam_pin_ui.c").read_text()
        self.assertIn("PIN_AV_PX         100", pin_ui)
        self.assertIn("PIN_AV_CY         62", pin_ui)
        self.assertIn("PIN_DOTS_CY       130", pin_ui)
        self.assertIn("PIN_PROMPT_Y      141", pin_ui)
        self.assertIn("PIN_KP_TOP_Y      164", pin_ui)
        self.assertIn("PIN_KP_ROW_H      68", pin_ui)
        self.assertIn("PIN_KP_GAP        5", pin_ui)
        self.assertIn("PIN_KP_DEL_OFS_X  -38", pin_ui)
        self.assertIn("(256 * 44) / 54", pin_ui)
        self.assertIn("lv_obj_set_size(s_av_fallback, 44, 44);", pin_ui)

        # Invariant: bottom row matches PIN_KP_ROW_H with zero vertical label offset (no stretched dome row)
        self.assertRegex(pin_ui, r"#define\s+PIN_KP_BOT_H\s+PIN_KP_ROW_H\b")
        self.assertNotIn("PIN_KP_BOT_LBL_Y", pin_ui)
        self.assertNotIn("PIN_KP_BOT_OFS_Y", pin_ui)
        self.assertNotRegex(pin_ui.lower(), r"dome row|mock v2")
        bot_styles = re.search(r"BOT_STYLES\[3\]\s*=\s*\{(.*?)\};", pin_ui, re.S)
        self.assertIsNotNone(bot_styles)
        for row_match in re.finditer(r"\{[^}]*,\s*([^,\s}]+)\s*\}", bot_styles.group(1)):
            self.assertEqual(row_match.group(1), "0", "bottom row labels must stay vertically centred")

        # Numeric layout invariants derived from header #defines
        def _def_int(name: str) -> int:
            m = re.search(rf"#define\s+{name}\s+(-?\d+)\b", pin_ui)
            self.assertIsNotNone(m, f"missing #define {name}")
            return int(m.group(1))

        screen_h = _def_int("PIN_SCREEN_H")
        av_px = _def_int("PIN_AV_PX")
        av_cy = _def_int("PIN_AV_CY")
        dots_d = _def_int("PIN_DOT_D")
        dots_cy = _def_int("PIN_DOTS_CY")
        prompt_y = _def_int("PIN_PROMPT_Y")
        prompt_h = _def_int("PIN_PROMPT_H")
        kp_top_y = _def_int("PIN_KP_TOP_Y")
        kp_row_h = _def_int("PIN_KP_ROW_H")
        kp_gap = _def_int("PIN_KP_GAP")
        kp_top_h = 3 * kp_row_h + 2 * kp_gap
        kp_bot_y = kp_top_y + kp_top_h + kp_gap
        kp_bot_end = kp_bot_y + kp_row_h
        self.assertGreaterEqual(av_cy - av_px // 2, 0)
        self.assertLessEqual(av_cy + av_px // 2, dots_cy - dots_d // 2)
        self.assertLessEqual(dots_cy + dots_d // 2, prompt_y)
        self.assertLessEqual(prompt_y + prompt_h, kp_top_y)
        self.assertLessEqual(kp_bot_end, screen_h)
        # All 4 rows equal height: top matrix / 3 rows == bottom matrix / 1 row
        self.assertEqual((kp_top_h - 2 * kp_gap) // 3, kp_row_h)
        self.assertEqual((kp_top_h - 2 * kp_gap) % 3, 0)
        self.assertEqual(kp_bot_end - kp_bot_y, kp_row_h)

        self.assertIn("muse_pam_keypad_create", pin_ui)
        self.assertIn("Resetting pairing erases Wi-Fi, pairing, and PIN.", pin_ui)
        # Never logs PIN / salt / hash
        for m in re.finditer(r"(ESP_LOG[EWIDV]|printf)\([^;]*;", pin_ui, re.S):
            args = re.sub(r'"(\\.|[^"\\])*"', '""', m.group(0))
            self.assertNotRegex(args, r"\b(digits|salt|hash|s_entry|s_first)\b")

        # Audit gates: aux double-press BLE phone setup + incoming reply + volume swipe
        inp = (MUSE / "muse_input.c").read_text()
        self.assertIn("if (!muse_passcode_locked()) {\n                toggle_phone_setup();", inp)
        voice = (MUSE / "muse_voice.c").read_text()
        self.assertIn("muse_chat_incoming() && !muse_passcode_locked()", voice)
        ui = (MUSE / "muse_ui.c").read_text()
        self.assertIn("passcode_ui_enabled()", ui)
        self.assertIn("muse_passcode_locked() || muse_passcode_ui_covering() ||", ui)


if __name__ == "__main__":
    unittest.main()
