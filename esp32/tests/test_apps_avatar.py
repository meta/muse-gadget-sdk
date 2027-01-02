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

"""Exercise app admission with an animated face and a counted decoder hold."""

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


class AppsAvatarTest(unittest.TestCase):
    def test_launch_and_release(self):
        apps = (ROOT / "components/muse_apps/muse_apps.c").read_text()
        run = apps.split("static void run(req_t *r)", 1)[1].split("\n}", 1)[0]
        self.assertLess(run.index("muse_apps_vm_file_read("), run.index("launch_budget("))
        self.assertLess(run.index("launch_budget("), run.index("if (budget < BUDGET_MIN_BYTES)"))
        # Replacement and preemption go through stop. A startup trap calls both.
        for fn in ("stop", "run_failed"):
            body = apps.split("static void " + fn + "(", 1)[1].split("\n}", 1)[0]
            self.assertIn("release_avatar();", body)
        budgets = apps[apps.index("static size_t budget_now("):apps.index("/* The loaded app's budget")]
        limits = "\n".join(line for line in apps.splitlines() if line.startswith(
            ("#define RESERVE_BYTES ", "#define BUDGET_MIN_BYTES ", "#define BUDGET_MAX_BYTES ")))
        driver = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#define K 1024u
#define MALLOC_CAP_SPIRAM 1
static size_t available;
static size_t heap_caps_get_free_size(unsigned cap) { assert(cap == MALLOC_CAP_SPIRAM); return available; }
#if CONFIG_MUSE_AVATAR_ANIMATIONS
static int holds = 1, drops;
static bool pinned, timeout;
static bool muse_avatar_motion_yield(bool pause) {
    holds += pause ? 1 : -1;
    if (pause && !timeout) available += 256*K;
    return !timeout;
}
static void muse_avatar_motion_drop_frame(void) {
    assert(holds == 2 && !timeout);
    ++drops;
    if (!pinned) available += 128*K;
}
#endif
''' + limits + "\n" + budgets + r'''
int main(void) {
    available = 4*1024*K;
    assert(launch_budget(0) == 2048*K);
    release_avatar();
    available = 1600*K;
#if CONFIG_MUSE_AVATAR_ANIMATIONS
    assert(holds == 1 && launch_budget(64*K) == 1024*K);
    assert(holds == 2 && drops == 1);
    release_avatar();
    release_avatar();
    assert(holds == 1);
    available = 1856*K;
    assert(launch_budget(0) == 1088*K && drops == 1);  /* keep the frame */
    release_avatar();
    available = 1600*K;
    pinned = true;
    assert(launch_budget(64*K) < BUDGET_MIN_BYTES && drops == 2);
    release_avatar();
    available = 1600*K;
    timeout = true;
    assert(launch_budget(64*K) < BUDGET_MIN_BYTES && drops == 2);
    release_avatar();
    assert(holds == 1);
#else
    assert(launch_budget(64*K) == 640*K);
    release_avatar();
#endif
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "budget.c"
            src.write_text(driver)
            exe = src.with_suffix("")
            for enabled in (0, 1):
                subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Werror",
                                *sanitizer_flags(), f"-DCONFIG_MUSE_AVATAR_ANIMATIONS={enabled}",
                                str(src), "-o", str(exe)], check=True)
                subprocess.run([str(exe)], check=True)
