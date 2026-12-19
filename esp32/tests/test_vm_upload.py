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

"""components/muse/muse_vm_upload.c, the gadget's file write, shared by
the WebAssembly apps and the features outside them (vm_upload_harness.c,
against a scripted Link session): POST /fs/upload with the gadget's headers,
the multipart body in pieces the smallest session takes, which a form parser
reads back as the path, overwrite, create_parent and the file's exact bytes;
the answer, a refusal (its bytes made printable), a session that's down or
ends mid-body, a failed send and no answer each end it as muse_vm_upload.h
says; a success before the body's end isn't one; and a late frame of an
upload that ended never touches the next."""

from __future__ import annotations

import email.parser
import email.policy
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
HEADERS = ("esp_log.h", "esp_mac.h", "esp_random.h", "esp_timer.h", "freertos/FreeRTOS.h", "freertos/semphr.h",
           "freertos/task.h", "muse_link.h", "sdkconfig.h")


class VmUploadTest(unittest.TestCase):
    def test_the_request_and_its_endings(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            for name in HEADERS:
                (out / name).parent.mkdir(parents=True, exist_ok=True)
                (out / name).write_text('#include "vm_upload_fakes.h"\n')
            # Compiled from beside the fakes, so its own "muse_link.h" is the fake one.
            for name in ("muse_vm_upload.c", "muse_vm_upload.h"):
                shutil.copy(MUSE / name, out / name)
            binary = out / "vm_upload_harness"
            proc = subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", *sanitizer_flags(), "-g",
                                   "-I", str(out), "-I", str(TESTS), str(TESTS / "vm_upload_harness.c"),
                                   str(out / "muse_vm_upload.c"), "-o", str(binary)],
                                  text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            body = out / "body"
            proc = subprocess.run([str(binary), str(body)], capture_output=True, timeout=120)
            self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())
            msg = email.parser.BytesParser(policy=email.policy.HTTP).parsebytes(body.read_bytes())
            self.assertTrue(msg.is_multipart())
            fields = [(p.get_param("name", header="content-disposition"), p.get_payload(decode=True))
                      for p in msg.iter_parts()]
            data = bytes((i * 13 + (i >> 9)) & 0xFF for i in range(153600))
            self.assertEqual(fields, [("path", b"workspace/gadgets/devices/MuseGadget-A1B2C3/camera/photo.jpg"),
                                      ("overwrite", b"true"), ("create_parent", b"true"), ("file", data)])


if __name__ == "__main__":
    unittest.main()
