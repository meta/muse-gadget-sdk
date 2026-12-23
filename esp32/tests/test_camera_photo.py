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

"""main/camera_photo.c, the Stack-Chan's camera.capture and camera.last_photo
(camera_photo_harness.c, against a fake camera, photo store, upload and
session): one job at a time, another refused as busy; the resolution's two
values; the reply's payload; an upload or a store that fails leaves the
capture a success that says so; camera output only while the proof holds;
no photo shown between the bands of a picture still downloading; and
camera.last_photo's answers."""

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
from host_cjson import cjson_dir, cjson_source  # noqa: E402
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
TESTS = ROOT / "tests"
HEADERS = ("esp_err.h", "esp_heap_caps.h", "esp_log.h", "esp_timer.h", "freertos/FreeRTOS.h",
           "freertos/idf_additions.h", "freertos/task.h", "mbedtls/base64.h")


class CameraPhotoTest(unittest.TestCase):
    def test_jobs_replies_and_failures(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            for name in HEADERS:
                (out / name).parent.mkdir(parents=True, exist_ok=True)
                (out / name).write_text('#include "camera_photo_fakes.h"\n')
            (out / "sdkconfig.h").write_text("#define CONFIG_SPIRAM_XIP_FROM_PSRAM 1\n")
            binary = out / "camera_photo_harness"
            proc = subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", *sanitizer_flags(), "-g",
                                   "-I", str(out), "-I", str(TESTS), "-I", str(ROOT / "main"),
                                   "-I", str(ROOT / "components" / "muse"), "-I", str(ROOT / "components" / "camera"),
                                   *cjson_source(cjson_dir()),
                                   str(TESTS / "camera_photo_harness.c"), str(ROOT / "main" / "camera_photo.c"),
                                   "-o", str(binary)],
                                  text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            proc = subprocess.run([str(binary)], capture_output=True, timeout=120,
                                  env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1"})
            self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())


    def test_both_commands_need_the_token_proof(self) -> None:
        # app.c's dispatch of the two, compiled as it is: without this connection's proof neither runs.
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        app = (ROOT / "main" / "app.c").read_text()
        start = app.index("#if CONFIG_MUSE_STACKCHAN_CAMERA\n    if (strcmp(command, \"camera.capture\") == 0 ||")
        dispatch = app[start:app.index("#endif", start) + len("#endif")]
        error = app[app.index("static cJSON *command_error("):]
        error = error[:error.index("\n}\n") + 3]
        harness = f"""
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#define CONFIG_MUSE_STACKCHAN_CAMERA 1
typedef unsigned noise_ctrl_session_generation_t;
static bool proof;
static int captures, lasts;
static bool camera_output_ok(void) {{ return proof; }}
static cJSON *camera_photo_capture(const cJSON *p, const char *id, noise_ctrl_session_generation_t g, bool (*ok)(void))
{{ (void)p; (void)id; (void)g; assert(ok == camera_output_ok); captures++; return cJSON_CreateObject(); }}
static cJSON *camera_photo_last(const char *id, noise_ctrl_session_generation_t g, bool (*ok)(void))
{{ (void)id; (void)g; assert(ok == camera_output_ok); lasts++; return cJSON_CreateObject(); }}
{error}
static cJSON *dispatch(const char *command, cJSON *params, const char *request_id,
                       noise_ctrl_session_generation_t session_generation)
{{
{dispatch}
    return NULL;
}}
static void refused(const char *command)
{{
    cJSON *r = dispatch(command, NULL, "req", 1);
    assert(r && !strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "error"), "code")->valuestring, "proof_required"));
    cJSON_Delete(r);
}}
int main(void)
{{
    refused("camera.capture");
    refused("camera.last_photo");
    assert(captures == 0 && lasts == 0);
    proof = true;
    cJSON_Delete(dispatch("camera.capture", NULL, "req", 1));
    cJSON_Delete(dispatch("camera.last_photo", NULL, "req", 1));
    assert(captures == 1 && lasts == 1);
    puts("ok");
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "harness.c").write_text(harness)
            binary = out / "proof"
            proc = subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", *sanitizer_flags(), "-g",
                                   *cjson_source(cjson_dir()), str(out / "harness.c"), "-o", str(binary)],
                                  text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            proc = subprocess.run([str(binary)], capture_output=True, timeout=60)
            self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())


if __name__ == "__main__":
    unittest.main()
