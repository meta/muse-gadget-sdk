# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0
"""Host tests for Wave Charm instant voice actions: the matcher and the hooks' wiring."""

import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"

GUARD = "#if defined(CONFIG_MUSE_INSTANT_ACTIONS) && CONFIG_MUSE_INSTANT_ACTIONS"

FX_STATUS = r"\nRates 24 Dec | updated 2h ago"

# (utterance, the line it is shown as). Brightness is shown as the firmware does: level 50, floor 10.
MUST_MATCH = [
    ("200 times 19", "200 x 19 = 3,800"),
    ("200 x 19", "200 x 19 = 3,800"),
    ("200 × 19", "200 x 19 = 3,800"),
    ("What's 200 times 19?", "200 x 19 = 3,800"),
    ("12.5 plus 7.25", "12.5 + 7.25 = 19.75"),
    ("1,000 minus 1", "1,000 - 1 = 999"),
    ("10 divided by 4", "10 / 4 = 2.5"),
    ("two hundred times nineteen", "200 x 19 = 3,800"),
    ("500 baht in rupees", "500 THB = 1,370 INR" + FX_STATUS),
    ("100 dollars to baht", "100 USD = 3,391 THB" + FX_STATUS),
    ("convert 1000 INR to USD", "1,000 INR = 10.77 USD" + FX_STATUS),
    ("how much is 50 USD in THB", "50 USD = 1,695 THB" + FX_STATUS),
    ("brightness 10 percent", "Brightness 10%"),
    ("set brightness to 50", "Brightness 50%"),
    ("Set the brightness to 50%.", "Brightness 50%"),
    ("dimmer", "Brightness 30%"),
    ("brighter", "Brightness 70%"),
    # Beyond the plan's list: spellings and edges the grammar promises.
    ("200x19", "200 x 19 = 3,800"),
    ("what is 2+2 equals", "2 + 2 = 4"),
    ("calculate 5 - 3 =", "5 - 3 = 2"),
    ("muse, 7 over 2", "7 / 2 = 3.5"),
    ("hey muse, 6 multiplied by 7", "6 x 7 = 42"),
    ("3 - -2", "3 - -2 = 5"),
    ("twenty-five plus three hundred and four", "25 + 304 = 329"),
    ("nine hundred ninety nine thousand nine hundred ninety nine plus one", "999,999 + 1 = 1,000,000"),
    ("two point five times four", "2.5 x 4 = 10"),
    ("$50 to baht", "50 USD = 1,695 THB" + FX_STATUS),
    ("2,500 rupees into dollars", "2,500 INR = 26.91 USD" + FX_STATUS),
    ("100 US dollars in Thai baht", "100 USD = 3,391 THB" + FX_STATUS),
    ("please brightness 5", "Brightness 10%"),
    ("make it dimmer", "Brightness 30%"),
    ("raise brightness", "Brightness 70%"),
    ("screen brightness 100", "Brightness 100%"),
    ("brightness fifty", "Brightness 50%"),
]

MUST_FALL_THROUGH = [
    "what's 200 times 19 and remind me tomorrow",
    "200 times 19 times 3",
    "divide 10 by 0",
    "10 divided by 0",
    "500 euros in rupees",
    "100 yen to baht",
    "500 baht",
    "baht to rupees",
    "convert 100 dollars to dollars",
    "what's the brightness",
    "is it bright outside",
    "brightness 150",
    "brightness minus 5",
    "set a timer for 10 minutes",
    "volume to 50",
    "what is the weather",
    "tell me about 200 people",
    "",
    ".",
    "a" * 1024,
    "こんにちは",
    "twenty-something times four",
    # Near misses of the closed lists.
    "what's 500 baht in rupees",
    "brightness -5",
    "what is brightness 50",
    "ok",
    "muse,",
    "please remind me to dim the screen",
    "2 plus",
    "plus 2 3",
    "(2 plus 3) times 4",
    "one hundred hundred times two",
    "thousand times two",
]

# They match, but formatting must fail: an error, or FX without valid rates.
FORMAT_ERRORS_WITH_INVALID_RATES = [
    "500 baht in rupees",
    "100 dollars to baht",
    "convert 1000 INR to USD",
    "how much is 50 USD in THB",
]


def read(name):
    return (MUSE / name).read_text()


def function_body(text, signature):
    """The text of the function starting at `signature`, braces matched."""
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    raise AssertionError("unbalanced " + signature)


def gated_blocks(text):
    """Every block of text under the instant-actions guard, up to its #endif (no nesting inside them)."""
    blocks = []
    pos = 0
    while True:
        start = text.find(GUARD, pos)
        if start < 0:
            return blocks
        depth = 0
        for m in re.finditer(r"^[ \t]*#\s*(if|ifdef|ifndef|endif)\b", text[start:], re.M):
            depth += -1 if m.group(1) == "endif" else 1
            if depth == 0:
                end = start + m.end()
                break
        blocks.append(text[start:end])
        pos = end


class InstantActionsTest(unittest.TestCase):
    def run_cases(self, cases):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            binary = tmp / "instant"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")),
                "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                *sanitizer_flags(),
                "-I", str(MUSE),
                str(MUSE / "muse_instant.c"),
                str(MUSE / "muse_pam_apps_core.c"),
                str(ROOT / "tests" / "instant_actions_harness.c"),
                "-lm", "-o", str(binary),
            ], check=True)
            cases_file = tmp / "cases.tsv"
            cases_file.write_text("".join("%s\t%s\t%s\n" % c for c in cases), encoding="utf-8")
            res = subprocess.run(
                [str(binary), str(cases_file)],
                capture_output=True,
                text=True,
                timeout=30,
                env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"},
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            return res.stdout

    def test_every_must_match_phrase_and_its_line(self):
        out = self.run_cases([("M", phrase, line) for phrase, line in MUST_MATCH])
        self.assertIn("OK (%d cases)" % len(MUST_MATCH), out)

    def test_every_near_miss_falls_through(self):
        out = self.run_cases([("N", phrase, "") for phrase in MUST_FALL_THROUGH])
        self.assertIn("OK (%d cases)" % len(MUST_FALL_THROUGH), out)

    def test_invalid_rates_and_errors_fall_through(self):
        cases = [("I", phrase, "") for phrase in FORMAT_ERRORS_WITH_INVALID_RATES]
        self.assertIn("OK", self.run_cases(cases))

    def test_a_matcher_and_formatter_need_no_heap_or_idf(self):
        src = read("muse_instant.c") + read("muse_instant.h")
        for banned in ("malloc", "calloc", "realloc", "free(", "esp_", "freertos", "lvgl", "lv_"):
            self.assertNotIn(banned, src)
        self.assertNotRegex(read("muse_instant.c"), r"^static [^(]*\b[a-z_]+\s*(=|;)", re.M)  # no static state

    def test_source_wiring_call_hook(self):
        call = read("muse_voice_call.cpp")
        self.assertEqual(call.count("muse_instant_match("), 1)
        self.assertIn(GUARD, call)
        helper = function_body(call, "static bool instant_answer(")
        self.assertLess(helper.index("muse_passcode_locked()"), helper.index("muse_instant_match("))
        self.assertIn("muse_settings_set_brightness(", helper)
        self.assertNotIn("else", re.sub(r"\belse if\b", "", helper.replace("// ", "")))
        case = function_body(call, "case MUSE_VC_EV_USER_TEXT:")
        gate = case.index(GUARD)
        self.assertLess(gate, case.index("muse_chat_tail_words("))
        block = gated_blocks(case)[0]
        self.assertIn("instant_answer(decode_caption(ev.text)", block)
        self.assertIn("muse_voice_call_barge_in();", block)
        self.assertIn("emit(MUSE_VOICE_CALL_EV_HEARD, local);", block)
        self.assertNotRegex(block, r"\belse\b")
        # A miss: the existing statements, unchanged and after the gated block.
        tail = case[case.index("#endif"):]
        self.assertIn("muse_chat_tail_words(decode_caption(ev.text), heard, sizeof(heard));", tail)
        self.assertIn("if (heard[0]) emit(MUSE_VOICE_CALL_EV_HEARD, heard);", tail)
        # Every use of the matcher, the lock and the settings is under the guard.
        gated = "".join(gated_blocks(call))
        for symbol in ("muse_instant_match(", "muse_passcode_locked()", "muse_settings_set_brightness(",
                       "muse_pam_fx_rates("):
            self.assertEqual(gated.count(symbol), call.count(symbol), symbol)
        self.assertIn("#include \"muse_instant.h\"", gated)

    def test_source_wiring_voice_note_hook_is_show_only(self):
        chat = read("muse_chat_session.cpp")
        self.assertEqual(chat.count("muse_instant_match("), 1)
        helper = function_body(chat, "static bool instant_answer(")
        self.assertLess(helper.index("muse_passcode_locked()"), helper.index("muse_instant_match("))
        note = function_body(chat, "static void note_transcript(")
        # The timing mark is unconditional (log only); the answer is gated, emitted and marked, never a cancel.
        self.assertLess(note.index("mark(M_HEARD);"), note.index(GUARD))
        block = gated_blocks(note)[0]
        self.assertIn("emit(MUSE_CHAT_EV_HEARD, local);", block)
        self.assertIn("mark(M_LOCAL);", block)
        self.assertNotRegex(block, r"\belse\b")
        for text in (helper, note):
            self.assertNotIn("muse_chat_turn_cancel", text)
            self.assertNotIn("turn_finish", text)
            self.assertNotIn("send_cancel", text)
        self.assertNotIn("muse_chat_turn_cancel", "".join(gated_blocks(chat)))
        # This turn only: a running, released note; the placeholder is skipped; the attachment cut off.
        self.assertIn("s_turn.phase == P_IDLE || s_turn.text || !s_marks[M_RELEASE] || s_marks[M_HEARD] || !is_user_id(id)", note)
        self.assertIn('"[Voice note]"', note)
        self.assertIn('"\\n[file:"', note)
        # It sits in the message.user branch, after the existing bookkeeping and before its return.
        user = chat[chat.index('!strcmp(event, "message.user")'):]
        user = user[:user.index("return;\n    }") + 1]
        self.assertIn("strlcpy(s_turn.user_row", user)
        self.assertLess(user.index("strlcpy(s_turn.user_row"), user.index("note_transcript(payload, id);"))
        # The marks reach the timing log.
        self.assertIn('"heard", "local"', re.sub(r"\s+", " ", chat))
        self.assertRegex(chat, r"M_AUDIO, M_HEARD, M_LOCAL, M_COUNT")

    def test_call_latency_log_has_no_user_text(self):
        call = read("muse_voice_call.cpp")
        log = function_body(call, "static void lat_log(")
        self.assertIn("speech-end->heard", log)
        self.assertIn("first reply audio", log)
        self.assertNotIn("text", log.replace("->local", ""))
        self.assertNotIn("%s", log)

    def test_cached_rates_accessor(self):
        ui = read("muse_pam_apps_ui.c")
        body = function_body(ui, "bool muse_pam_fx_rates(")
        self.assertLess(body.index("nvs_load_once();"), body.index("portENTER_CRITICAL(&s_rate_lock);"))
        self.assertIn("*out = s_rates;", body)
        self.assertIn("return out->valid;", body)
        for fetch in ("fx_fetch_task", "start_fetch_if_online", "esp_http_client"):
            self.assertNotIn(fetch, body)
        self.assertIn("bool muse_pam_fx_rates(muse_curr_rates_t *out);", read("muse_instant.h"))

    def test_build_wiring(self):
        cmake = read("CMakeLists.txt")
        match = re.search(r"if\(CONFIG_MUSE_PAM_BUILTIN_APPS AND NOT CONFIG_MUSE_UI_FREEINK\)\n\s+list\(APPEND srcs ([^)]*)\)",
                          cmake)
        self.assertIsNotNone(match)
        self.assertIn('"muse_instant.c"', match.group(1))
        self.assertIn('"muse_pam_apps_core.c"', match.group(1))


if __name__ == "__main__":
    unittest.main()
