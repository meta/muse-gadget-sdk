# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0
"""Host tests for Wave Charm built-in Calculator and Currency apps."""

import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"


class PamBuiltinAppsTest(unittest.TestCase):
    def test_core_logic_and_geometry(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "pam_apps"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")),
                "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                *sanitizer_flags(),
                "-I", str(MUSE),
                str(MUSE / "muse_pam_apps_core.c"),
                str(ROOT / "tests" / "pam_builtin_apps_harness.c"),
                "-lm", "-o", str(binary),
            ], check=True)
            res = subprocess.run(
                [str(binary)],
                check=True,
                capture_output=True,
                text=True,
                timeout=10,
                env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0",
                     "UBSAN_OPTIONS": "halt_on_error=1"},
            )
            self.assertIn("OK", res.stdout)

    def test_kconfig_gating_and_no_new_fonts(self):
        kconfig = (MUSE / "Kconfig").read_text()
        self.assertIn("config MUSE_PAM_BUILTIN_APPS", kconfig)

        pam_cfg = (ROOT / "devices" / "sdkconfig.pam-puck").read_text()
        self.assertIn("CONFIG_MUSE_PAM_BUILTIN_APPS=y", pam_cfg)
        self.assertNotIn("CONFIG_MUSE_WASM_APPS=y", pam_cfg)
        self.assertNotIn("CONFIG_MUSE_APP_VIEW=y", pam_cfg)
        self.assertNotIn("CONFIG_LV_FONT_MONTSERRAT_40=y", pam_cfg)
        self.assertNotIn("CONFIG_LV_FONT_MONTSERRAT_48=y", pam_cfg)

        cmake = (MUSE / "CMakeLists.txt").read_text()
        self.assertIn("if(CONFIG_MUSE_PAM_BUILTIN_APPS AND NOT CONFIG_MUSE_UI_FREEINK)", cmake)
        self.assertIn("muse_pam_apps_core.c", cmake)
        self.assertIn("muse_pam_apps_ui.c", cmake)

        ui = (MUSE / "muse_pam_apps_ui.c").read_text()
        self.assertNotIn("muse_font_digits_40", ui)
        self.assertNotIn("lv_roller_create", ui)
        self.assertNotIn("lv_roller_class", ui)
        self.assertIn("esp_crt_bundle_attach", ui)
        self.assertIn("disable_auto_redirect = true", ui)
        self.assertIn("muse_pam_keypad_create", ui)
        kp = (MUSE / "muse_pam_keypad.c").read_text()
        self.assertIn("lv_buttonmatrix_create", kp)
        self.assertIn("LV_EVENT_LONG_PRESSED", ui)
        self.assertIn(
            "lv_buttonmatrix_set_button_ctrl(bm, CURR_BTN_0, LV_BUTTONMATRIX_CTRL_CLICK_TRIG);",
            ui,
        )
        self.assertEqual(ui.count("LV_BUTTONMATRIX_CTRL_CLICK_TRIG"), 1)
        self.assertIn("muse_curr_zero_on_long_press", ui)
        self.assertIn("muse_curr_zero_on_release_key", ui)
        self.assertIn("hold .", ui)
        self.assertIn("start_fetch_if_online", ui)
        self.assertNotIn("MUSE_PAM_CALC_TITLE", ui)
        self.assertNotIn('lv_label_set_text_static(title, "Calculator")', ui)
        self.assertIn('".", "0", LV_SYMBOL_BACKSPACE, ""', ui)
        self.assertIn("MUSE_PAM_CALC_EQ_Y", ui)


if __name__ == "__main__":
    unittest.main()
