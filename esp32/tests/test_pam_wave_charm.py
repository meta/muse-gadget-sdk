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

"""Pam puck guards: 30 s one-send voice notes, half-duplex calls with a BOOT-tap interrupt."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components/muse"


def read(*parts: str) -> str:
    return (ROOT.joinpath(*parts)).read_text()


def pam_config() -> dict[str, str]:
    out = {}
    for line in read("devices", "sdkconfig.pam-puck").splitlines():
        if line.startswith("CONFIG_") and "=" in line:
            k, v = line.split("=", 1)
            out[k] = v
    return out


def function(src: str, head: str) -> str:
    start = src.index(head)
    end = src.index("\n}\n", start)
    return src[start:end]


class PamVoiceNoteCap(unittest.TestCase):
    def setUp(self) -> None:
        self.voice = (MUSE / "muse_voice.c").read_text()

    def test_pam_builds_the_opus_note_path(self) -> None:
        cfg = pam_config()
        self.assertEqual(cfg.get("CONFIG_MUSE_LONG_VOICE_NOTE"), "y")
        self.assertEqual(cfg.get("CONFIG_MUSE_PAM_OFFLINE_NOTES"), "y")

    def test_hard_30_second_cap_in_one_preallocated_segment(self) -> None:
        m = re.search(r"#if OPUS_NOTE\n(?:/\*.*?\*/\n)?#define MAX_SECS (\d+)\n", self.voice, re.S)
        self.assertIsNotNone(m)
        self.assertEqual(m.group(1), "30")
        self.assertIn("#define OPUS_SEG_SECS 30", self.voice)
        # One segment: can_record() allocates all of it before the note starts,
        # so the caption's cap (caption_cap = MAX_FRAMES) is the real cap.
        self.assertIn("size_t caption_cap = MAX_FRAMES;", self.voice)

    def test_no_live_streaming_while_recording(self) -> None:
        record = function(self.voice, "static bool record(bool seeded")
        opus_part = record.split("#if OPUS_NOTE", 1)[1].split("#else", 1)[0]
        self.assertNotIn("go_live", opus_part)
        self.assertIn("#if !OPUS_NOTE\n        if (tick && HAVE_REC && !s_live", record)
        self.assertRegex(self.voice, r"#if !OPUS_NOTE[^\n]*\n/\* Gives Muse what it has room for")

    def test_one_note_is_one_send(self) -> None:
        finish = function(self.voice, "static bool finish_note(void)")
        opus = finish.split("#if OPUS_NOTE", 1)[1].split("#else", 1)[0]
        self.assertEqual(opus.count("muse_chat_turn_begin()"), 1)
        self.assertEqual(opus.count("feed_rest_opus("), 1)
        self.assertIn("!s_held_count", opus)   # saved notes go first, in order
        self.assertIn("muse_chat_turn_cancel()", opus)

    def test_no_buffer_is_a_clear_failure_not_a_stream(self) -> None:
        can = function(self.voice, "static bool can_record(void)")
        self.assertIn('go_idle("NOT RECORDED - low memory");', can)

    def test_unsent_notes_say_not_sent(self) -> None:
        hold = function(self.voice, "static void hold_rec(bool tried)")
        pam = hold.split("#if CONFIG_MUSE_PAM_OFFLINE_NOTES", 1)[1].split("#else\n#if CONFIG_MUSE_RESEND_NOTES", 1)[0]
        self.assertIn('"NOT SENT - saved, will retry"', pam)
        self.assertIn('"NOT SENT - saved for online"', pam)
        self.assertNotIn('"Saved, will try again"', pam)

    def test_legacy_queued_notes_stay_readable(self) -> None:
        # Notes saved by 1.1.0's 3-minute mode must still load and send whole.
        self.assertIn("#define MUSE_OFFLINE_MAX_FRAMES (16000u * 180u)",
                      (MUSE / "muse_offline_notes.h").read_text())

    def test_docs_state_the_cap(self) -> None:
        doc = read("docs", "pam-puck.md")
        self.assertIn("hard **30 seconds**", doc)
        self.assertNotIn("3 minutes (180 seconds)", doc)


class PamCallHalfDuplex(unittest.TestCase):
    def test_no_voice_barge_in_keys(self) -> None:
        cfg = pam_config()
        for key in ("CONFIG_MUSE_VOICE_SOFTWARE_AEC", "CONFIG_MUSE_VOICE_AEC_REF_DELAY_CHUNKS",
                    "CONFIG_MUSE_AVATAR_CALL_PLAYBACK"):
            self.assertNotIn(key, cfg)
        # The Waveshare 1.75C has no hardware echo cancellation: no duplex talker gate either.
        self.assertNotIn("echo_cancelled", read("components", "muse", "boards", "board_waveshare_s3_175c.c"))

    def test_boot_tap_interrupts_and_talk_button_still_ends(self) -> None:
        self.assertEqual(pam_config().get("CONFIG_MUSE_AUX_TAP_INTERRUPTS_CALL"), "y")
        aux = function((MUSE / "muse_input.c").read_text(), "static void aux_button(bool pressed, bool edge)")
        self.assertIn("call_tap = !swallow && muse_voice_in_call();", aux)
        self.assertIn("muse_voice_call_barge_in();", aux)
        # The tap re-arms on every press (a second tap interrupts again).
        self.assertLess(aux.index("call_tap = !swallow"), aux.index("muse_voice_call_barge_in();"))
        self.assertIn("In a call, press to hang up", (MUSE / "muse_voice.c").read_text())

    def test_call_avatar_holds_still(self) -> None:
        ui = (MUSE / "muse_ui.c").read_text()
        self.assertIn("pose.mode = MUSE_MODE_IDLE;\n        pose.level = 0;", ui)


if __name__ == "__main__":
    unittest.main()
