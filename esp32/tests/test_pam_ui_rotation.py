# SPDX-License-Identifier: Apache-2.0
"""Host tests for Wave Charm central 90-degree UI rotation (CONFIG_MUSE_PAM_UI_ROTATION)."""

import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags  # noqa: E402

CC = shlex.split(os.environ.get("CC", "cc"))
ROOT = Path(__file__).resolve().parents[1]


class PamUiRotationTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which(CC[0]), "requires a C compiler")
    def test_rotation_math_and_touch_transform(self):
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / "pam_ui_rotation"
            subprocess.run(
                [
                    *CC,
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    *sanitizer_flags(),
                    "-I",
                    ROOT / "components/muse",
                    ROOT / "components/muse/muse_avatar_render.c",
                    ROOT / "tests/pam_ui_rotation_harness.c",
                    "-o",
                    exe,
                ],
                check=True,
            )
            subprocess.run([exe], check=True)

    def test_kconfig_and_pam_puck_wiring(self):
        kconfig = (ROOT / "components/muse/Kconfig").read_text()
        self.assertIn("config MUSE_PAM_UI_ROTATION", kconfig)
        block = kconfig[kconfig.index("config MUSE_PAM_UI_ROTATION") :]
        block = block[: block.index("\n    config ")]
        self.assertIn("depends on MUSE_BOARD_WAVESHARE_S3_175C && !MUSE_SCREEN_ROTATION", block)
        self.assertIn("range 0 3", block)
        self.assertIn("default 0", block)

        pam_cfg = (ROOT / "devices/sdkconfig.pam-puck").read_text()
        matches = re.findall(r"^CONFIG_MUSE_PAM_UI_ROTATION=(\d+)$", pam_cfg, re.M)
        self.assertEqual(matches, ["1"])

    def test_board_and_touch_central_wiring(self):
        # Waveshare 1.75C must stay in native BSP-verified upright mode (MADCTL 0x00,
        # gap 6,0, TE sync enabled) so CO5300 MV/MX window quirks cannot shift rows
        # or leave unwritten green edge lines.
        board = (ROOT / "components/muse/boards/board_waveshare_s3_175c.c").read_text()
        board_code = re.sub(r"/\*.*?\*/|//[^\n]*", "", board, flags=re.S)
        self.assertIn("muse_lcd_bands_set_gap(6, 0);", board_code)
        self.assertIn("muse_lcd_bands_set_te(LCD_TE);", board_code)
        for forbidden in (
            "esp_lcd_panel_swap_xy(",
            "esp_lcd_panel_mirror(",
            "esp_lcd_panel_set_gap(",
            "muse_co5300_rotation(",
            "CONFIG_MUSE_PAM_UI_ROTATION",
        ):
            self.assertNotIn(forbidden, board_code)

        bands = (ROOT / "components/muse/boards/muse_lcd_bands.c").read_text()
        for token in (
            "CONFIG_MUSE_PAM_UI_ROTATION",
            "LCD_BANDS_ROTATE",
            "muse_panel_window(",
            "muse_rotate_piece(",
        ):
            self.assertIn(token, bands)

        touch = (ROOT / "components/muse/muse_touch.c").read_text()
        self.assertEqual(touch.count("muse_touch_position_clamped("), 2)
        self.assertIn("CONFIG_MUSE_PAM_UI_ROTATION", touch)

    def test_matches_stopwatch_co5300_table(self):
        stopwatch = (ROOT / "components/muse/boards/board_m5stack_stopwatch.c").read_text()
        m = re.search(r"ROTATIONS\[4\] = \{(.*?)\};", stopwatch, re.S)
        self.assertIsNotNone(m)
        rows = re.findall(
            r"\{\s*(true|false),\s*(true|false),\s*(true|false),\s*([^,]+),\s*([^,]+),\s*(\d)\s*\}",
            m.group(1),
        )
        self.assertEqual(len(rows), 4)
        by_geom = {}
        for swap, mx, my, gx, gy, geom in rows:
            gx_val = 6 if "LCD_GAP_X" in gx and "LCD_MEM" not in gx else (8 if "LCD_MEM" in gx else int(gx))
            gy_val = 6 if "LCD_GAP_X" in gy and "LCD_MEM" not in gy else (8 if "LCD_MEM" in gy else int(gy))
            by_geom[int(geom)] = (swap == "true", mx == "true", my == "true", gx_val, gy_val)
        self.assertEqual(
            by_geom,
            {
                0: (False, False, False, 6, 0),
                1: (True, True, False, 0, 6),
                2: (False, True, True, 8, 0),
                3: (True, False, True, 0, 8),
            },
        )

    def test_avatar_and_screens_go_through_lvgl(self):
        muse_dir = ROOT / "components/muse"
        direct_calls = re.compile(
            r"\b(?:draw_frame|draw_windows|muse_lcd_bands_frame|muse_lcd_bands_windows|esp_lcd_panel_draw_bitmap)\s*\("
        )
        raw_touch = re.compile(r"\besp_lcd_touch_(?:read_data|get_coordinates|get_data)\s*\(")
        checked = []
        for pattern in (
            "muse_avatar*.c",
            "muse_pixel*.c",
            "muse_ui.c",
            "muse_pam_apps_ui.c",
            "muse_home.c",
            "muse_passcode_ui.c",
            "muse_settings_ui.c",
            "muse_work_status*.c",
            "muse_clock*.c",
            "muse_menu.c",
        ):
            for path in sorted(muse_dir.glob(pattern)):
                text = path.read_text()
                checked.append(path.name)
                self.assertIsNone(direct_calls.search(text), f"direct panel blit in {path.name}")
                self.assertIsNone(raw_touch.search(text), f"raw touch read in {path.name}")
        self.assertIn("muse_ui.c", checked)
        ui = (muse_dir / "muse_ui.c").read_text()
        self.assertIn("lv_image_create(face)", ui)
        self.assertIn("lv_image_set_src(s_canvas, &s_muse_src)", ui)
        self.assertIn("lv_image_decoder_set_get_area_cb", ui)


if __name__ == "__main__":
    unittest.main()
