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

"""main/photo_store.c (photo_store_harness.c, against a partition in RAM that
behaves like NOR flash and can lose power mid-write): the last photo reads
back as written and a new one replaces it; a save cut short, a damaged byte
or an owner change's wipe leaves no photo, never part of one; a table without
the partition keeps none; no photo is kept or handed out while the gadget
changes hands; and the stored layout is the one photo_store.h documents."""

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
TESTS = ROOT / "tests"
HEADERS = ("esp_heap_caps.h", "esp_log.h", "esp_partition.h", "esp_rom_crc.h", "esp_timer.h", "sdkconfig.h",
           "freertos/FreeRTOS.h", "freertos/semphr.h",
           "esp_err.h")


class PhotoStoreTest(unittest.TestCase):
    def test_keeps_one_photo_whole_or_none(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            for name in HEADERS:
                (out / name).parent.mkdir(parents=True, exist_ok=True)
                (out / name).write_text('#include "photo_store_fakes.h"\n')
            binary = out / "photo_store_harness"
            proc = subprocess.run([*cc, "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror", *sanitizer_flags(),
                                   "-g", "-I", str(out), "-I", str(TESTS), "-I", str(ROOT / "main"),
                                   str(TESTS / "photo_store_harness.c"), "-o", str(binary)],
                                  text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            proc = subprocess.run([str(binary)], capture_output=True, timeout=120)
            self.assertEqual((proc.returncode, proc.stdout), (0, b"ok\n"), proc.stderr.decode())

    def test_the_table_holds_one_capped_photo(self) -> None:
        # The Stack-Chan's table: partitions_muse.csv but for a shorter mg_queue and the photo partition in its
        # tail, each 4 KB aligned, the photo's the fewest sectors for the header and one 150 KB JPEG.
        def rows(name):
            out = []
            for line in (ROOT / name).read_text().splitlines():
                cols = [c.strip() for c in line.split("#")[0].split(",")]
                if len(cols) >= 5 and cols[0]:
                    size = cols[4]
                    size = int(size[:-1]) << 20 if size.endswith("M") else int(size, 0)
                    out.append((cols[0], cols[1], cols[2], int(cols[3], 0), size))
            return out
        base, chan = rows("partitions_muse.csv"), rows("partitions_muse_stackchan.csv")
        self.assertEqual(chan[:len(base) - 1], base[:-1])   # nothing before mg_queue moves
        queue, photo = chan[-2], chan[-1]
        self.assertEqual((queue[0], queue[3]), ("mg_queue", base[-1][3]))
        self.assertEqual((photo[0], photo[1], photo[2]), ("photo", "data", "0x50"))
        self.assertEqual(queue[3] + queue[4], photo[3])
        self.assertEqual(photo[3] + photo[4], base[-1][3] + base[-1][4])   # the 16 MB's end
        header = 32
        jpeg_max = 150 * 1024
        self.assertEqual(photo[4], -(-(header + jpeg_max) // 4096) * 4096)
        self.assertEqual((photo[3] % 4096, queue[4] % 4096), (0, 0))
        overlay = (ROOT / "devices/sdkconfig.muse-m5stack-stackchan").read_text()
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_muse_stackchan.csv"', overlay)


if __name__ == "__main__":
    unittest.main()
