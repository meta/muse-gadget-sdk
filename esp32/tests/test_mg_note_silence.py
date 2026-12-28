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

"""Host test for the push-to-talk silent-note gate (mg_note_silence.h)."""

from __future__ import annotations

import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MG_INC = ROOT / "components" / "muse_gadget_ble" / "include"


class NoteSilenceGateTest(unittest.TestCase):
    def test_gate_cases(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        for opt in ("-O0", "-O2"):
            with tempfile.TemporaryDirectory() as tmp:
                binary = Path(tmp) / "mg_note_silence"
                built = subprocess.run(
                    [*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", opt,
                     *sanitizer_flags(),
                     "-I", str(MG_INC),
                     str(ROOT / "tests" / "mg_note_silence_harness.c"),
                     "-o", str(binary)],
                    capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
                ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
                self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
                self.assertIn("mg_note_silence ok", ran.stdout)

    def test_muse_voice_drops_silent_note_before_finish(self) -> None:
        voice = (ROOT / "components" / "muse" / "muse_voice.c").read_text()
        self.assertIn('#include "mg_note_silence.h"', voice)
        keep_fn = voice[voice.index("static void keep("):]
        keep_fn = keep_fn[:keep_fn.index("\n}\n")]
        self.assertIn("mg_note_silence_push(&st->silence,", keep_fn)
        caller = voice[voice.index("bool ok = record(synthetic,"):]
        gate_at = caller.index("if (s_rec_silent && held >= MIN_HELD_FRAMES)")
        finish_at = caller.index("pending_down = finish_note();")
        self.assertLess(gate_at, finish_at)
        gate_block = caller[gate_at:finish_at]
        self.assertIn("muse_chat_turn_cancel();", gate_block)
        self.assertIn("drop_rec();", gate_block)
        self.assertIn("go_idle(CAPTION_NOTHING_HEARD);", gate_block)
        self.assertIn("ESP_LOGI(TAG,", gate_block)


if __name__ == "__main__":
    unittest.main()
