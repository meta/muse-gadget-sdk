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

"""Run the canvas example with and without room for a full-screen bitmap."""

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


class CanvasExampleTest(unittest.TestCase):
    def test_failed_setup_exits_without_drawing(self):
        sdk = ROOT / "components/muse_apps/sdk"
        driver = r'''
#include <assert.h>
#include "examples/canvas_effects.c"

static int fail_at, step, exits, logs, cards;

static int32_t result(int32_t ok) {
    assert(!exits);
    return ++step == fail_at ? ERR_NO_MEMORY : ok;
}
int32_t sys_info(int32_t key) { return key == INFO_SAFE_INSET ? 0 : 466; }
void sys_log(const char *message) { assert(*message); logs++; }
void sys_exit(void) { exits++; }
int32_t ui_create(int32_t type, int32_t parent) { return result(2); }
int32_t ui_set(int32_t obj, int32_t prop, int32_t value) { return result(0); }
int32_t cv_fill(int32_t canvas, int32_t color) { return result(0); }
int32_t ui_style_create(void) { return result(3); }
int32_t ui_style_set(int32_t style, int32_t prop, int32_t value) { assert(style == 3); return 0; }
int32_t cv_rect_style(int32_t canvas, int32_t x, int32_t y, int32_t w, int32_t h, int32_t style) {
    assert(canvas == 2 && style == 3 && !exits);
    cards++;
    return 0;
}
int main(void) {
    for (fail_at = 1; fail_at <= 5; ++fail_at) {
        step = exits = logs = 0;
        on_start();
        assert(step == fail_at && exits == 1 && logs == 1 && cards == 0);
    }
    fail_at = step = exits = logs = 0;
    on_start();
    assert(!exits && !logs && cards == 2);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "canvas.c"
            src.write_text(driver)
            exe = src.with_suffix("")
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Werror",
                            *sanitizer_flags(), "-I", str(sdk), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
