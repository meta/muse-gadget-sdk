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

"""camera.capture's photo saved in Muse's files (main/camera_upload.c), on the host, and the shared command that
returns its path for every camera board."""

from __future__ import annotations

import json
import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # its helpers, also when run from esp32/ as tests.<module>
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
FAKES = {
    "esp_heap_caps.h": """#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define heap_caps_malloc(n, caps) malloc(n)
#define heap_caps_free free
""",
    "esp_log.h": """#include <stdio.h>
#define ESP_LOGI(tag, ...) ((void)(tag), (void)snprintf(NULL, 0, __VA_ARGS__))
#define ESP_LOGW ESP_LOGI
""",
    "esp_random.h": "#include <stdint.h>\nuint32_t esp_random(void);\n",
    "esp_timer.h": "#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
    "freertos/FreeRTOS.h": """typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) (void)(m)
#define portEXIT_CRITICAL(m) (void)(m)
#define pdMS_TO_TICKS(ms) (ms)
""",
    "freertos/task.h": "void vTaskDelay(int ms);\n",
    "mbedtls/base64.h": """#include <stddef.h>
#include <string.h>
static inline int mbedtls_base64_decode(unsigned char *dst, size_t cap, size_t *len, const unsigned char *src,
                                        size_t n) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned v = 0;
    int bits = 0;
    *len = 0;
    for (size_t i = 0; i < n && src[i] != '='; i++) {
        const char *p = strchr(T, src[i]);
        if (!p) return -0x2C;
        v = v << 6 | (unsigned)(p - T);
        if ((bits += 6) >= 8) {
            if (*len == cap) return -0x2A;
            dst[(*len)++] = (unsigned char)(v >> (bits -= 8));
        }
    }
    return 0;
}
""",
}


class CameraUploadTest(unittest.TestCase):
    def build(self, folder, program):
        source, exe = Path(folder) / "program.c", Path(folder) / "run"
        source.write_text(program)
        link_fakes = ROOT / "tests/link_fakes"
        r = subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                            *sanitizer_flags(), "-I", str(link_fakes), "-I", str(ROOT / "main"), str(source),
                            str(link_fakes / "cJSON.c"), "-o", str(exe)], text=True, capture_output=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return exe

    def test_upload(self):
        with tempfile.TemporaryDirectory(prefix="camera-upload-") as name:
            fakes = Path(name) / "fakes"
            for path, text in FAKES.items():
                (fakes / path).parent.mkdir(parents=True, exist_ok=True)
                (fakes / path).write_text("#pragma once\n" + text)
            link_fakes = ROOT / "tests/link_fakes"
            exe = Path(name) / "run"
            cc = shlex.split(os.environ.get("CC", "cc"))
            # The clock is the harness's, so the photo's name is known.
            (fakes / "fake_clock.h").write_text("#include <sys/time.h>\nint fake_gettimeofday(struct timeval *tv, "
                                                "void *tz);\n#define gettimeofday fake_gettimeofday\n")
            r = subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", *sanitizer_flags(), "-g", "-D_GNU_SOURCE",
                                "-include", str(fakes / "fake_clock.h"),
                                "-I", str(fakes), "-I", str(link_fakes), "-I", str(ROOT / "main"),
                                str(ROOT / "main/camera_upload.c"), str(ROOT / "tests/camera_upload_harness.c"),
                                str(link_fakes / "cJSON.c"), "-o", str(exe)], text=True, capture_output=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stderr)

    def test_the_shared_command_answers_as_beken_does(self):
        # main/app.c's camera_payload() itself, with the upload and the proof given.
        app = (ROOT / "main/app.c").read_text()
        code = app[app.index("static const char *camera_payload("):]
        code = code[:code.index("\n}\n") + 3]
        program = """
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "cJSON.h"
#include "camera_upload.h"
typedef uint64_t noise_ctrl_session_generation_t;
static uint32_t noise_ctrl_session_live_of(noise_ctrl_session_generation_t g) { return (uint32_t)g; }
static bool s_saved, s_proof;
static size_t s_bytes;
static bool camera_output_ok(void) { return s_proof; }
bool camera_upload(uint32_t session, const char *b64, camera_upload_t *out) {
    (void)session; (void)b64;
    *out = (camera_upload_t){.path = "workspace/devices/camera/a.jpg", .width = 640, .height = 480, .bytes = s_bytes,
                             .error = s_saved ? NULL : "no device session"};
    return s_saved;
}
""" + code + """
int main(int argc, char **argv) {
    (void)argc;
    s_saved = atoi(argv[1]);
    s_bytes = (size_t)atoi(argv[2]);
    s_proof = atoi(argv[3]);
    cJSON *p = cJSON_CreateObject();
    const char *error = camera_payload(p, 7, "QUJD");
    char *text = cJSON_PrintUnformatted(p);
    puts(error ? error : text);
    cJSON_free(text);
    cJSON_Delete(p);
    return 0;
}
"""
        size = {"width": 640, "height": 480}
        with tempfile.TemporaryDirectory(prefix="camera-payload-") as name:
            exe = self.build(name, program)

            def answer(saved, size_bytes, proof):
                run = subprocess.run([str(exe), str(saved), str(size_bytes), str(proof)], text=True,
                                     capture_output=True, timeout=30)
                self.assertEqual(run.returncode, 0, run.stderr)
                return run.stdout.strip()

            self.assertEqual(json.loads(answer(1, 90000, 1)),
                             {"format": "jpeg", "path": "workspace/devices/camera/a.jpg", **size, "bytes": 90000})
            self.assertEqual(json.loads(answer(0, 90000, 1)),
                             {"format": "jpeg-base64", **size, "bytes": 90000, "data_base64": "QUJD",
                              "note": "not saved to your files (no device session); sent inline"})
            self.assertIn("token proof", answer(0, 9000, 0))

    def test_one_command_at_a_time_held_until_answered(self):
        # main/app.c's handler and task: busy while one runs, and the hold ends on every way out, after the answer.
        app = (ROOT / "main/app.c").read_text()
        state = app[app.index("typedef struct {\n    noise_ctrl_session_generation_t session_generation;\n"
                              "    char request_id[64];\n} watcher_camera_task_args_t;"):]
        state = state[:state.index("\n}\n") + 3]   # its arguments, the flag and camera_command_end()
        task = app[app.index("static void watcher_camera_capture_task(void *arg) {"):]
        task = task[:task.index("\n}\n") + 3]
        handler = app[app.index('    if (strcmp(command, "camera.capture") == 0) {'):]
        handler = handler[:handler.index("\n    }\n") + 7]
        program = """
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "noise_control.h"
#define pdPASS 1
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define vTaskDeleteWithCaps(t) ((void)(t))
static uint32_t s_hold;
static bool s_proof = true, s_no_task, s_no_memory, s_photo = true;
static char s_answer[200];
static void (*s_run)(void *);
static void *s_arg;
static void *maybe_calloc(size_t n, size_t size) { return s_no_memory ? NULL : calloc(n, size); }
void noise_ctrl_task_hold(noise_task_t kind, uint32_t ms) { assert(kind == NOISE_TASK_CAMERA); s_hold = ms; }
static bool camera_output_ok(void) { return s_proof; }
static bool camera_capture_base64(char **image, const char **error) {
    *image = s_photo ? strdup("QUJD") : NULL;
    *error = s_photo ? NULL : "no picture";
    return s_photo;
}
static const char *camera_payload(cJSON *p, noise_ctrl_session_generation_t g, const char *image) {
    (void)p; (void)g; (void)image;
    return NULL;
}
static cJSON *cJSON_AddObjectToObject(cJSON *o, const char *name) {
    cJSON *child = cJSON_CreateObject();
    cJSON_AddItemToObject(o, name, child);
    return child;
}
static void stack_monitor_record(void *t) { (void)t; }
void noise_ctrl_send_command_result(noise_ctrl_session_generation_t g, const char *id, cJSON *result) {
    assert(g == 7 && !strcmp(id, "r1") && s_hold == CAMERA_COMMAND_MS);   /* still held as the answer goes */
    char *text = cJSON_PrintUnformatted(result);
    snprintf(s_answer, sizeof(s_answer), "%s", text);
    cJSON_free(text);
    cJSON_Delete(result);
}
static int xTaskCreateWithCaps(void (*run)(void *), const char *name, int stack, void *arg, int prio, void *out,
                               int caps) {
    (void)name; (void)stack; (void)prio; (void)out; (void)caps;
    if (s_no_task) return 0;
    s_run = run;
    s_arg = arg;
    return pdPASS;
}
static cJSON *command_error(const char *code, const char *message) {
    (void)message;
    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "code", code);
    return e;
}
""" + state + task + """
#define calloc maybe_calloc
static cJSON *dispatch(const char *command, const char *request_id,
                       noise_ctrl_session_generation_t session_generation) {
""" + handler + """
    return NULL;
}
#undef calloc
static void expect(const char *want) {
    cJSON *r = dispatch("camera.capture", "r1", 7);
    char *text = cJSON_PrintUnformatted(r);
    if (!strstr(text, want)) { fprintf(stderr, "%s, not %s\\n", text, want); exit(1); }
    cJSON_free(text);
    cJSON_Delete(r);
}
static void finish(const char *want) {
    s_run(s_arg);
    assert(strstr(s_answer, want) && !s_hold);
}
int main(void) {
    s_proof = false;
    expect("proof_required");
    assert(!s_hold);
    s_proof = true;
    s_no_memory = true;
    expect("out_of_memory");
    assert(!s_hold);
    s_no_memory = false;
    s_no_task = true;
    expect("out_of_memory");
    assert(!s_hold);
    s_no_task = false;
    expect("_async");
    assert(s_hold == CAMERA_COMMAND_MS);
    expect("busy");
    assert(s_hold == CAMERA_COMMAND_MS);   /* the refused one leaves the first one's hold */
    finish("\\"ok\\":true");
    s_photo = false;
    expect("_async");
    finish("no picture");
    s_photo = true;
    expect("_async");
    s_proof = false;   /* the proof goes while the camera runs */
    finish("token proof");
    puts("ok");
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="camera-command-") as name:
            exe = self.build(name, program)
            r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stderr)


if __name__ == "__main__":
    unittest.main()
