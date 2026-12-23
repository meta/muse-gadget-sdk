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

"""components/muse/boards/stackchan_camera.c (stackchan_camera_harness.c,
against a scripted BSP, esp_video device, JPEG encoder and screen): the
camera notice shows before the sensor leaves reset, the frame kept is the
first after auto exposure settles, esp_video starts once and stays, a
normal teardown leaves the stream stopped, the device closed and the sensor
in reset (a stream that won't stop keeps its device and buffers, a reset
that won't go low keeps the notice up; both keep the camera off), the JPEG
quality steps down to the first that fits 150 KB, a 320x240 photo is the
frame halved, the photo fills the screen for 10 s, and none of a photo's
own allocations stays once it's released."""

from __future__ import annotations

import os
import re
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
BOARDS = ROOT / "components" / "muse" / "boards"
TESTS = ROOT / "tests"

# Every header the driver includes, each standing for the one fakes header.
HEADERS = ("esp_err.h", "esp_check.h", "esp_heap_caps.h", "esp_jpeg_enc.h", "esp_log.h", "esp_timer.h",
           "esp_video_device.h", "esp_video_init.h", "esp_video_ioctl.h", "fcntl.h", "unistd.h", "sys/ioctl.h",
           "sys/mman.h", "bsp/esp-bsp.h", "freertos/FreeRTOS.h", "freertos/task.h", "linux/videodev2.h",
           "muse_board.h", "muse_input.h", "muse_lvgl_hold.h", "muse_pmu.h", "muse_ui.h", "muse_voice.h", "sdkconfig.h",
           "esp_cam_ctlr_dvp.h", "esp_cache.h", "driver/i2c_master.h")


class StackChanCameraTest(unittest.TestCase):
    def test_notice_settle_quality_sizes_screen_and_release(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            for name in HEADERS:
                (out / name).parent.mkdir(parents=True, exist_ok=True)
                (out / name).write_text('#include "stackchan_camera_fakes.h"\n')
            binary = out / "stackchan_camera_harness"
            proc = subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Wno-sign-compare", "-Werror",
                                   *sanitizer_flags(), "-g",
                                   "-I", str(out), "-I", str(TESTS), "-I", str(BOARDS),
                                   "-I", str(ROOT / "components" / "camera"),
                                   str(TESTS / "stackchan_camera_harness.c"), str(BOARDS / "stackchan_camera.c"),
                                   str(ROOT / "components" / "camera" / "camera.c"), "-o", str(binary)],
                                  text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            # Each lasting until a restart, its own run: "off", the board's power-off; "sccb", a first capture's SCCB
            # device; "video-init", esp_video's first start failing part-way; "streamoff", a stream that won't stop;
            # "no-sensor", none found at esp_video's one start; "aw-add", the AW9523's handle not added at first; "high-latch", P1_0 already high.
            for args in ([], ["off"], ["sccb"], ["video-init"], ["streamoff"], ["no-sensor"], ["aw-add"], ["high-latch"]):
                proc = subprocess.run([str(binary), *args], capture_output=True, timeout=120)
                self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())


if __name__ == "__main__":
    unittest.main()
