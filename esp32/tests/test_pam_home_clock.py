# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Verify the puck side-stack clock (mock v10), geometry, colors, and SNTP sync."""

import math
import os
import re
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class PamHomeClockTest(unittest.TestCase):
    def _extract_format_code(self):
        ui = (ROOT / "components/muse/muse_ui.c").read_text()
        typedef = ui[ui.index("typedef struct {\n    char weekday[8];"):ui.index("static lv_obj_t *s_clock_wd;")]
        func = ui[ui.index("static bool home_clock_format("):ui.index("static void set_digit_pair(")]
        return typedef + "\n" + func

    def test_clock_format_12h_and_minute_key(self):
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
''' + self._extract_format_code() + r'''
int main(void) {
    pam_home_clock_t out;
    struct tm tm = {0};

    /* Unset clock clears outputs and returns false. */
    assert(!home_clock_format(false, &tm, &out));
    assert(out.weekday[0] == '\0' && out.hour[0] == '\0' && out.minute[0] == '\0' && out.minute_key == -1);
    assert(!home_clock_format(true, NULL, &out));

    /* Sun 27 Dec 2026 19:36:59 -> Sun / 27 / Dec + 07 / 36 / PM. */
    tm.tm_year = 126;
    tm.tm_mon = 11;
    tm.tm_mday = 27;
    tm.tm_yday = 360;
    tm.tm_wday = 0;
    tm.tm_hour = 19;
    tm.tm_min = 36;
    tm.tm_sec = 59;
    assert(home_clock_format(true, &tm, &out));
    assert(strcmp(out.weekday, "Sun") == 0);
    assert(strcmp(out.day, "27") == 0);
    assert(strcmp(out.month, "Dec") == 0);
    assert(strcmp(out.hour, "07") == 0);
    assert(strcmp(out.minute, "36") == 0);
    assert(strcmp(out.ampm, "PM") == 0);
    int key1 = out.minute_key;
    assert(key1 > 0);

    /* Same minute, different second -> same minute key. */
    tm.tm_sec = 0;
    assert(home_clock_format(true, &tm, &out));
    assert(out.minute_key == key1);

    /* Next minute -> new minute key. */
    tm.tm_min = 37;
    assert(home_clock_format(true, &tm, &out));
    assert(strcmp(out.minute, "37") == 0);
    assert(out.minute_key == key1 + 1);

    /* Midnight -> 12:05 AM; single-digit day zero-padded "08". */
    tm.tm_mon = 9;
    tm.tm_mday = 8;
    tm.tm_yday = 280;
    tm.tm_wday = 4;
    tm.tm_hour = 0;
    tm.tm_min = 5;
    assert(home_clock_format(true, &tm, &out));
    assert(strcmp(out.weekday, "Thu") == 0);
    assert(strcmp(out.day, "08") == 0);
    assert(strcmp(out.month, "Oct") == 0);
    assert(strcmp(out.hour, "12") == 0);
    assert(strcmp(out.minute, "05") == 0);
    assert(strcmp(out.ampm, "AM") == 0);

    /* Noon -> 12:00 PM. */
    tm.tm_hour = 12;
    tm.tm_min = 0;
    assert(home_clock_format(true, &tm, &out));
    assert(strcmp(out.hour, "12") == 0);
    assert(strcmp(out.minute, "00") == 0);
    assert(strcmp(out.ampm, "PM") == 0);

    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.c"
            exe = Path(tmp) / "t"
            src.write_text(code)
            cc = shlex.split(os.environ.get("CC", "cc"))
            subprocess.run(cc + ["-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_profile_flags_and_side_stack_geometry(self):
        cfg = (ROOT / "devices/sdkconfig.pam-puck").read_text()
        for expected in (
            "CONFIG_LV_FONT_MONTSERRAT_18=y",
            "CONFIG_MUSE_PAM_HOME_CLOCK=y",
            "CONFIG_MUSE_AVATAR_CANVAS_PX=416",
            "CONFIG_MUSE_AVATAR_FULL_BLEED=y",
        ):
            self.assertIn(expected, cfg)
        # Keep the full 65 KiB Montserrat 40 font out of pam-puck XIP PSRAM so
        # the 240 px avatar clip decoder stays well above its PSRAM admission floor.
        self.assertNotIn("CONFIG_LV_FONT_MONTSERRAT_40=y", cfg)

        digits_font = (ROOT / "components/muse/fonts/muse_font_digits_40.c").read_text()
        self.assertIn("const lv_font_t muse_font_digits_40 =", digits_font)
        self.assertIn(".range_start = 48, .range_length = 10", digits_font)
        self.assertIn(".line_height = 44", digits_font)
        bm_bytes = len(re.findall(r"0x[0-9a-fA-F]+", digits_font.split("glyph_bitmap[]")[1].split("};")[0]))
        self.assertLessEqual(bm_bytes, 4096)

        ui = (ROOT / "components/muse/muse_ui.c").read_text()
        self.assertIn("update_home_clock(s_home_clock_paired, true);", ui)
        self.assertIn("hide side mic and power icons; physical controls and speaker stay", ui)
        self.assertIn("build_speaker(face, spk_x, spk_y);", ui)
        self.assertIn("lv_obj_set_style_bg_opa(s_state_lbl, LV_OPA_TRANSP, 0);", ui)
        self.assertIn("0xf5f4fa", ui)
        self.assertIn("0xa78bfa", ui)
        self.assertIn("0x968faf", ui)
        self.assertIn("PAM_CLOCK_ACCENT_COLOR;   /* lavender Ready matching side clock */", ui)

        def const(name):
            prefix = f"#define {name} "
            for line in ui.splitlines():
                if line.startswith(prefix):
                    return int(line[len(prefix):].strip())
            raise AssertionError(f"missing {name}")

        # Exact mock v10 centers & uniform 44 px pitch.
        self.assertEqual(const("PAM_CLOCK_LEFT_X"), 74)
        self.assertEqual(const("PAM_CLOCK_RIGHT_X"), 392)
        self.assertEqual(const("PAM_CLOCK_DATE_W_Y"), 242)
        self.assertEqual(const("PAM_CLOCK_DATE_D_Y"), 286)
        self.assertEqual(const("PAM_CLOCK_DATE_M_Y"), 330)
        self.assertEqual(const("PAM_CLOCK_TIME_H_Y"), 190)
        self.assertEqual(const("PAM_CLOCK_TIME_M_Y"), 234)
        self.assertEqual(const("PAM_CLOCK_TIME_P_Y"), 278)
        self.assertEqual(const("PAM_CLOCK_DIGIT_W"), 26)
        self.assertEqual(const("PAM_CLOCK_DATE_D_Y") - const("PAM_CLOCK_DATE_W_Y"), 44)
        self.assertEqual(const("PAM_CLOCK_DATE_M_Y") - const("PAM_CLOCK_DATE_D_Y"), 44)
        self.assertEqual(const("PAM_CLOCK_TIME_M_Y") - const("PAM_CLOCK_TIME_H_Y"), 44)
        self.assertEqual(const("PAM_CLOCK_TIME_P_Y") - const("PAM_CLOCK_TIME_M_Y"), 44)

        # Every side-stack box clears the 466 px circle's inner progress ring (r=223).
        r_panel = 233
        ring_in = 223
        for cx, cy, hw, hh in (
            (74, 242, 22, 10),
            (74, 286, 26, 20),
            (74, 330, 22, 10),
            (392, 190, 26, 20),
            (392, 234, 26, 20),
            (392, 278, 22, 10),
        ):
            dx = max(abs(cx - hw - r_panel), abs(cx + hw - r_panel))
            dy = max(abs(cy - hh - r_panel), abs(cy + hh - r_panel))
            self.assertLess(math.hypot(dx, dy), ring_in)

        # Top status and Ready sit cleanly above the side clocks with zero overlap.
        self.assertLess(const("PAM_HOME_STATUS_Y") + 14, const("PAM_HOME_STATE_Y_READY"))
        self.assertLess(const("PAM_HOME_STATE_Y_READY") + 21, 82)

        # Left stack stays well below the untouched speaker button.
        spk_bottom_swollen = 233 + (-ring_in * 5 // 8) + (64 + 8) // 2
        self.assertGreater(const("PAM_CLOCK_DATE_W_Y") - 10, spk_bottom_swollen + 80)

        # Bottom-anchored 416x416 avatar canvas (+8.3% vs 384): zero bottom gutter,
        # Ready/speaker/side-clocks stay clear, both still & motion use cover-fill.
        self.assertIn("s_big_y = (s_h - s_canvas_px) / 2;", ui)
        self.assertIn("lv_obj_align(s_canvas, LV_ALIGN_CENTER, 0, s_big_y);", ui)
        self.assertIn("muse_avatar_cover_fill_plan(", ui)
        self.assertIn("muse_avatar_blit_alpha_cover_plan(", ui)
        self.assertIn("#if !CONFIG_MUSE_AVATAR_FULL_BLEED\n    move_muse(", ui)
        self.assertIn("muse_font_digits_40", ui)
        s_w, s_h, s_canvas_px = 466, 466, 416
        s_big_y = (s_h - s_canvas_px) // 2
        canvas_left = (s_w - s_canvas_px) // 2
        canvas_right = canvas_left + s_canvas_px
        canvas_top = s_h // 2 + s_big_y - s_canvas_px // 2
        canvas_bottom = s_h // 2 + s_big_y + s_canvas_px // 2
        self.assertEqual(s_big_y, 25)
        self.assertEqual(canvas_left, 25)
        self.assertEqual(canvas_right, 441)
        self.assertEqual(canvas_top, 50)
        self.assertEqual(canvas_bottom, 466)
        self.assertEqual(s_w - canvas_right, canvas_left)

    def test_sntp_offset_precedence_and_utc_conversion(self):
        clock_src = (ROOT / "components/muse/muse_clock.c").read_text()
        valid_after = next(
            line for line in clock_src.splitlines() if line.startswith("#define CLOCK_VALID_AFTER_MS ")
        )
        helpers = clock_src[
            clock_src.index("static bool clock_sntp_valid_ms("):clock_src.index("static void on_sntp_sync(")
        ]

        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
''' + valid_after + "\n" + helpers + "\n" + self._extract_format_code() + r'''
static void assert_local(int64_t unix_ms, int16_t offset_min,
                         const char *wd, const char *day, const char *mo,
                         const char *hr, const char *mn, const char *ap) {
    assert(clock_sntp_valid_ms(unix_ms));
    time_t local = (time_t)(unix_ms / 1000) + (time_t)offset_min * 60;
    struct tm tm;
    gmtime_r(&local, &tm);
    pam_home_clock_t out;
    assert(home_clock_format(true, &tm, &out));
    assert(strcmp(out.weekday, wd) == 0);
    assert(strcmp(out.day, day) == 0);
    assert(strcmp(out.month, mo) == 0);
    assert(strcmp(out.hour, hr) == 0);
    assert(strcmp(out.minute, mn) == 0);
    assert(strcmp(out.ampm, ap) == 0);
}

int main(void) {
    assert(!clock_sntp_valid_ms(0));
    assert(!clock_sntp_valid_ms(1704067199999LL));
    assert(clock_sntp_valid_ms(1704067200000LL));
    assert(clock_sntp_should_apply_default(false));
    assert(!clock_sntp_should_apply_default(true));

    /* 2026-12-27 12:36:00 UTC */
    const int64_t sun_1236_utc_ms = 1798374960000LL;
    assert_local(sun_1236_utc_ms, 420, "Sun", "27", "Dec", "07", "36", "PM");   /* UTC+7 */
    assert_local(sun_1236_utc_ms, 0, "Sun", "27", "Dec", "12", "36", "PM");     /* UTC+0 */
    assert_local(sun_1236_utc_ms, -300, "Sun", "27", "Dec", "07", "36", "AM");  /* UTC-5 */

    /* 2026-12-26 17:05:00 UTC rolls into Sunday 12:05 AM in UTC+7. */
    const int64_t sat_1705_utc_ms = 1798304700000LL;
    assert_local(sat_1705_utc_ms, 420, "Sun", "27", "Dec", "12", "05", "AM");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.c"
            exe = Path(tmp) / "t"
            src.write_text(code)
            cc = shlex.split(os.environ.get("CC", "cc"))
            subprocess.run(cc + ["-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

        cfg = (ROOT / "devices/sdkconfig.pam-puck").read_text()
        self.assertIn("CONFIG_MUSE_PAM_SNTP_SYNC=y", cfg)
        self.assertIn("CONFIG_MUSE_PAM_CLOCK_UTC_OFFSET_MIN=420", cfg)
        self.assertIn("CONFIG_LWIP_SNTP_MAX_SERVERS=2", cfg)
        self.assertIn("CONFIG_LWIP_SNTP_UPDATE_DELAY=3600000", cfg)
        self.assertIn('ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com")', clock_src)
        self.assertIn("cfg.wait_for_sync = false;", clock_src)
        self.assertIn("esp_sntp_restart();", clock_src)
        self.assertIn("explicit_offset", clock_src)
        ui_src = (ROOT / "components/muse/muse_ui.c").read_text()
        self.assertIn("muse_clock_sntp_tick(w.state == MUSE_WIFI_CONNECTED)", ui_src)
        self.assertIn("muse_clock_sntp_drain()", ui_src)
        doc = (ROOT / "docs/pam-puck.md").read_text()
        self.assertIn("pool.ntp.org", doc)
        self.assertIn("time.google.com", doc)
        self.assertIn("Asia/Bangkok", doc)
        self.assertIn("420", doc)

    def test_clock_get_allows_null_outputs(self):
        clock_src = (ROOT / "components/muse/muse_clock.c").read_text()
        func = clock_src[
            clock_src.index("void muse_clock_get("):clock_src.index("bool muse_clock_local(")
        ]

        code = r'''
#include <assert.h>
#include <stdint.h>
#include <sys/time.h>

#define SYNCED_MAGIC 0x434C4B53u

static uint32_t s_synced;
static int16_t s_offset = 420;
static uint8_t s_flags = 1;
static int s_load_calls;
static struct timeval s_fake_tv = { .tv_sec = 1798374960, .tv_usec = 123000 };

static void load(void) { s_load_calls++; }
static int fake_gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    *tv = s_fake_tv;
    return 0;
}
#define gettimeofday fake_gettimeofday
''' + func + r'''
int main(void) {
    int64_t ms = 0;
    int16_t off = -1;
    uint8_t fl = 0xff;

    /* Exact offline-note caller pattern: muse_clock_get(&unix_ms, NULL, NULL). */
    s_synced = 0;
    muse_clock_get(&ms, NULL, NULL);
    assert(ms == INT64_MIN);
    assert(s_load_calls == 1);

    s_synced = SYNCED_MAGIC;
    muse_clock_get(&ms, NULL, NULL);
    assert(ms == 1798374960123LL);

    muse_clock_get(NULL, &off, NULL);
    assert(off == 420);

    muse_clock_get(NULL, NULL, &fl);
    assert(fl == 1);

    muse_clock_get(NULL, NULL, NULL);

    ms = 0; off = -1; fl = 0xff;
    muse_clock_get(&ms, &off, &fl);
    assert(ms == 1798374960123LL && off == 420 && fl == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.c"
            exe = Path(tmp) / "t"
            src.write_text(code)
            cc = shlex.split(os.environ.get("CC", "cc"))
            subprocess.run(cc + ["-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
