# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


class LinkWakeTest(unittest.TestCase):
    def test_packet_bytes_and_rejected_addresses(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "link_wake_packet"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")),
                "-std=c11", "-Wall", "-Wextra", "-Werror", *sanitizer_flags(),
                "-I", str(ROOT / "main"),
                str(ROOT / "main/wake_on_lan_packet.c"),
                str(ROOT / "tests/link_wake_packet_harness.c"),
                "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True)

    def test_device_wake_is_opt_in_for_dispatch_and_advertisement(self):
        config = (ROOT / "main/Kconfig.projbuild").read_text()
        entry = config.split("config HOMEHUB_DEVICE_WAKE_BENCH", 1)[1].split("\n    config ", 1)[0]
        self.assertRegex(entry, r"(?m)^\s+default n$")
        self.assertIn("depends on HOMEHUB_TUNNEL && !MUSE_GADGET_BLE_STANDALONE", entry)
        gate = "#if CONFIG_HOMEHUB_DEVICE_WAKE_BENCH && !CONFIG_MUSE_GADGET_BLE_STANDALONE\n"
        for name, call in [("app.c", 'strcmp(command, "device.wake")'),
                           ("noise_control.cpp", 'add_command(commands, "device.wake"')]:
            with self.subTest(name=name):
                source = (ROOT / "main" / name).read_text()
                self.assertEqual(source.count(call), 1)
                preceding = source.split(call, 1)[0]
                self.assertIn(gate, preceding)
                self.assertNotIn("#endif", preceding.rsplit(gate, 1)[1])


if __name__ == "__main__":
    unittest.main()
