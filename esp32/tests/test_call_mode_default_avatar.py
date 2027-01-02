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

"""Call mode must show the default pixel avatar when personal-first has no frame."""

import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags  # noqa: E402

MUSE = Path(__file__).resolve().parents[1] / "components/muse"


def _helper_c() -> str:
    ui = (MUSE / "muse_ui.c").read_text()
    start = ui.index("bool muse_ui_avatar_personal_missing_uses_builtin(")
    end = ui.index("\n}\n", start) + 2
    return ui[start:end]


SOURCE_HEAD = r'''
#include <assert.h>
#include <stdbool.h>

'''
SOURCE_TAIL = r'''

int main(void)
{
    assert(muse_ui_avatar_personal_missing_uses_builtin(false, false, false));
    assert(muse_ui_avatar_personal_missing_uses_builtin(false, false, true));
    assert(muse_ui_avatar_personal_missing_uses_builtin(false, true, true));
    assert(muse_ui_avatar_personal_missing_uses_builtin(true, false, true));
    assert(!muse_ui_avatar_personal_missing_uses_builtin(true, false, false));
    assert(muse_ui_avatar_personal_missing_uses_builtin(true, true, true));
    assert(!muse_ui_avatar_personal_missing_uses_builtin(true, true, false));
    return 0;
}
'''


RT_STUB = '''
#include <stdbool.h>

bool muse_voice_in_call(void) { return true; }

bool muse_ui_voice_call_shows_builtin_avatar(void) { return muse_voice_in_call(); }

'''


class CallModeDefaultAvatar(unittest.TestCase):
    def test_frame_tick_call_builtin_under_realtime_voice_only(self):
        ui = (MUSE / "muse_ui.c").read_text()
        i = ui.index("bool call_builtin")
        chunk = ui[i - 80:i + 80]
        self.assertIn("CONFIG_MUSE_REALTIME_VOICE", chunk)
        dec = ui.index("if (muse_ui_voice_call_shows_builtin_avatar())", ui.index("muse_dec_get_area"))
        self.assertLess(dec, ui.index("bool personal = false", dec))

    def test_rt_without_avatar_sync_compiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "rt.c"
            exe = Path(tmp) / "rt"
            src.write_text("#include <assert.h>\n" + RT_STUB + _helper_c() + "\nint main(void) {\n"
                           "    assert(muse_ui_voice_call_shows_builtin_avatar());\n"
                           "    assert(muse_ui_avatar_personal_missing_uses_builtin(true, true, true));\n"
                           "    return 0;\n}\n")
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *sanitizer_flags(), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_call_resolves_to_builtin_not_blank(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "avatar.c"
            exe = Path(tmp) / "avatar"
            src.write_text(SOURCE_HEAD + _helper_c() + SOURCE_TAIL)
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *sanitizer_flags(), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()