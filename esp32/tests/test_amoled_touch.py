# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


class AmoledTouch(unittest.TestCase):
    def test_capture(self):
        tests = Path(__file__).resolve().parent
        muse = tests.parent / "components" / "muse"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "touch"
            (Path(tmp) / "esp_timer.h").touch()
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", tmp, "-I", muse, "-I", muse / "boards",
                            tests / "amoled_touch_harness.c", "-o", exe], check=True)
            subprocess.run([exe], check=True)
