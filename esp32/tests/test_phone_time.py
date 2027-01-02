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

"""Run the 2.16 display clock against a simulated phone, reset and NVS."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from host_sanitizers import sanitizer_flags  # noqa: E402


class PhoneTimeTest(unittest.TestCase):
    def test_clock_sources_and_owner_changes(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            for name in ("esp_attr", "esp_log", "esp_rtc_time", "esp_system", "esp_timer", "nvs", "freertos/FreeRTOS"):
                header = base / (name + ".h")
                header.parent.mkdir(exist_ok=True)
                header.touch()
            binary = base / "phone_time"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-parameter", *sanitizer_flags(), "-I", base, "-I", ROOT / "components/muse",
                ROOT / "tests/phone_time_harness.c", "-o", binary,
            ], check=True)
            env = {**os.environ, "TZ": "Pacific/Honolulu", "UBSAN_OPTIONS": "halt_on_error=1"}
            subprocess.run([binary], check=True, env=env)


if __name__ == "__main__":
    unittest.main()
