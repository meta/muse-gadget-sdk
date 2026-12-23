# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""The Stack-Chan camera's preview in muse_ui.c's picture
(camera_preview_harness.c, with muse_ui.c's own picture functions copied as
they are): the preview comes down at its 10 s; a drawing during it
(display.*, a session's image) wipes the photo completely before its first
rectangle and cancels its timer, so nothing of the photo remains; a timer's
cancel ahead of a picture leaves the preview its time; an app, a call or an
owner change takes it down; a replacement just before the expiry or the
take-down stays. And its notice (camera_notice_harness.c, muse_ui.c's notice
copied as it is): shown only once its frame is on a lit panel."""

from __future__ import annotations

import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # its helpers, also when run from esp32/ as tests.<module>
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"
TESTS = ROOT / "tests"
FUNCTIONS = ("static bool preview_covered(void)", "static void image_hide_locked(void)",
             "static void image_drop_locked(void)", "static void image_sync(void)", "bool muse_ui_image_draw(",
             "bool muse_ui_image_preview(", "void muse_ui_image_preview_end(void)",
             "void muse_ui_image_preview_drop(void)", "void muse_ui_image_abandon(void)",
             "void muse_ui_image_hide_after(", "void muse_ui_image_hide(void)")

NOTICE = ("static bool notice_step(", "static bool notice_lit(void)", "static void notice_ask(void)",
          "static void on_notice_frame(", "static void notice_hide_locked(void)", "static void camera_notice_tick(void)",
          "bool muse_ui_camera_notice_show(", "bool muse_ui_camera_notice_shown(void)",
          "void muse_ui_camera_notice_lost(void)", "void muse_ui_camera_notice_hide(void)")


def function(source: str, head: str) -> str:
    start = source.index(head)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return "static " + source[start:end] if not head.startswith("static") else source[start:end]


class CameraPreviewTest(unittest.TestCase):
    def test_a_drawing_wipes_the_photo_first(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        ui = (MUSE / "muse_ui.c").read_text()
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "camera_preview.inc").write_text("\n\n".join(function(ui, f) for f in FUNCTIONS) + "\n")
            binary = out / "camera_preview_harness"
            proc = subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                                   *sanitizer_flags(), "-g", "-I", str(out),
                                   str(TESTS / "camera_preview_harness.c"), "-o", str(binary)],
                                  text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            proc = subprocess.run([str(binary)], capture_output=True, timeout=120)
            self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())


    def test_the_notice_counts_once_on_a_lit_panel(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        ui = (MUSE / "muse_ui.c").read_text()
        start = ui.index("#define NOTICE_LOCK_MS")
        state = ui[start:ui.index("static void camera_notice_build(void)\n{", start)]
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            light = ui.index("#define BACKLIGHT_RETRY_US")
            brightness = ui[light:ui.index("static void apply_brightness(int pct)", light)] + function(
                ui, "static void apply_brightness(int pct)")
            (out / "camera_notice.inc").write_text(brightness + "\n" + state
                + "\n\n".join(function(ui[start:], f) for f in NOTICE) + "\n"
                + function(ui, "static bool update_sleep(void)") + "\n")
            binary = out / "camera_notice_harness"
            proc = subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                                   *sanitizer_flags(), "-g", "-I", str(out),
                                   str(TESTS / "camera_notice_harness.c"), "-o", str(binary)],
                                  text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            proc = subprocess.run([str(binary)], capture_output=True, timeout=120)
            self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())


if __name__ == "__main__":
    unittest.main()
