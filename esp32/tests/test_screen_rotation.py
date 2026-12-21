# SPDX-License-Identifier: Apache-2.0
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class ScreenRotation(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "requires a C compiler")
    def test_rotated_bands_and_touches_match(self):
        tests = Path(__file__).resolve().parent
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / "rotate"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", tests.parent / "components/muse",
                            tests / "rotation_harness.c", "-o", exe], check=True)
            subprocess.run([exe], check=True)
