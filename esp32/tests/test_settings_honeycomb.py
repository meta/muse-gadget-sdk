# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0.

"""Verify Wave Charm Settings home vertical-only 3/2 honeycomb."""

import os
import re
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HC_HEADER = ROOT / "components/muse/muse_settings_honeycomb.h"


class SettingsHoneycombTest(unittest.TestCase):
    def _run_c(self, body: str) -> None:
        code = f"""
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "{HC_HEADER}"

{body}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "hc_test.c"
            exe = Path(tmp) / "hc_test"
            src.write_text(code)
            cc = shlex.split(os.environ.get("CC", "cc"))
            subprocess.run(
                cc + ["-Wall", "-Wextra", "-Werror", str(src), "-lm", "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True)

    def test_geometry_scaling_and_3_2_rows(self):
        self._run_c(r"""
int main(void) {
    /* Exact geometry at 466 px. */
    muse_hc_geom_t g;
    muse_hc_geom_init(&g, 466, 466);
    assert(g.bubble_px == 119);
    assert(g.pitch_x == 140);
    assert(g.pitch_y == 122);
    assert(g.pitch_x - g.bubble_px == 21);
    assert(g.icon_px == 54);
    assert(g.pad_y == 150);

    /* Proportional scaling for other round boards. */
    const int sizes[] = { 466, 412, 360, 240 };
    const int expect_b[] = { 119, 105, 92, 61 };
    const int expect_px[] = { 140, 124, 108, 72 };
    const int expect_py[] = { 122, 108, 94, 63 };
    const int expect_ic[] = { 54, 48, 42, 28 };
    const int expect_pad[] = { 150, 133, 116, 77 };

    for (int s = 0; s < 4; s++) {
        muse_hc_geom_t gs;
        muse_hc_geom_init(&gs, sizes[s], sizes[s]);
        assert(gs.bubble_px == expect_b[s]);
        assert(gs.pitch_x == expect_px[s]);
        assert(gs.pitch_y == expect_py[s]);
        assert(gs.icon_px == expect_ic[s]);
        assert(gs.pad_y == expect_pad[s]);

        double radius = sizes[s] / 2.0;
        double br = gs.bubble_px / 2.0;
        int half_b = gs.bubble_px / 2;
        int ox = gs.screen_w / 2;

        /* Alternating 3/2 rows fit fully inside screen width and panel circle radius. */
        for (int i = 0; i < MUSE_HC_MAX_SLOTS; i++) {
            int row, col, row_len, xi, yi;
            muse_hc_slot_row_col(i, &row, &col, &row_len);
            muse_hc_slot_pos(&gs, i, &xi, &yi);

            assert(row_len == ((row % 2 == 0) ? 3 : 2));
            assert(yi == row * gs.pitch_y);
            assert(fabs((double)xi) + br <= radius);
            /* Pixel placement stays strictly within [0, screen_w]. */
            int left = ox + xi - half_b;
            int right = left + gs.bubble_px;
            assert(left >= 0 && right <= gs.screen_w);

            /* No two slots overlap or share coordinates. */
            for (int j = i + 1; j < MUSE_HC_MAX_SLOTS; j++) {
                int xj, yj;
                muse_hc_slot_pos(&gs, j, &xj, &yj);
                double d = hypot((double)(xi - xj), (double)(yi - yj));
                assert(d >= gs.bubble_px + 1);
            }
        }
    }

    /* Exact 466 px row coordinates for the 15 mock bubbles + extras. */
    const int expected[15][2] = {
        /* Row 0: [Sound, Display, Watch face] */
        { -140,   0 }, {    0,   0 }, {  140,   0 },
        /* Row 1: [Battery, Wi-Fi] */
        {  -70, 122 }, {   70, 122 },
        /* Row 2: [Bluetooth, Talk, Appearance] */
        { -140, 244 }, {    0, 244 }, {  140, 244 },
        /* Row 3: [Avatar, Passcode] */
        {  -70, 366 }, {   70, 366 },
        /* Row 4: [Muse, About, Power off] */
        { -140, 488 }, {    0, 488 }, {  140, 488 },
        /* Row 5: [Restart, Developer] */
        {  -70, 610 }, {   70, 610 },
    };
    for (int i = 0; i < 15; i++) {
        int xi, yi;
        muse_hc_slot_pos(&g, i, &xi, &yi);
        assert(xi == expected[i][0]);
        assert(yi == expected[i][1]);
    }
    /* Extras continue 3/2 pattern starting at row 6 (y = 732). */
    const int extras[7][2] = {
        { -140, 732 }, {    0, 732 }, {  140, 732 },
        {  -70, 854 }, {   70, 854 },
        { -140, 976 }, {    0, 976 },
    };
    for (int i = 0; i < 7; i++) {
        int xi, yi;
        muse_hc_slot_pos(&g, 15 + i, &xi, &yi);
        assert(xi == extras[i][0]);
        assert(yi == extras[i][1]);
    }
    return 0;
}
""")

    def test_reflow_and_vertical_reachability(self):
        self._run_c(r"""
static void assert_no_holes(const int *slots, int count, int expected_vis) {
    int seen[MUSE_HC_MAX_SLOTS] = {0};
    int vis = 0;
    for (int i = 0; i < count; i++) {
        if (slots[i] >= 0) {
            assert(slots[i] < expected_vis);
            assert(!seen[slots[i]]);
            seen[slots[i]] = 1;
            vis++;
        }
    }
    assert(vis == expected_vis);
    for (int s = 0; s < expected_vis; s++) {
        assert(seen[s] == 1);
    }
}

int main(void) {
    /* Indices: 0=Sound, 1=Display, 2=Watch face, 3=Battery, 4=Wi-Fi, 5=Bluetooth,
     * 6=Talk, 7=Appearance, 8=Avatar, 9=Passcode, 10=Muse, 11=About, 12=Power off,
     * 13=Restart, 14=Developer, 15=Live call, 16=Chat, 17=Run apps, 18=Apps */
    enum { N = 19 };
    bool vis[N];
    int slots[N];

    for (int i = 0; i < N; i++) vis[i] = true;
    vis[2] = false;  /* Watch face */
    vis[14] = false; /* Developer */
    vis[18] = false; /* Apps */
    int n1 = muse_hc_assign_slots(vis, N, slots);
    assert(n1 == 16);
    assert_no_holes(slots, N, 16);
    assert(slots[0] == 0);
    assert(slots[1] == 1);
    assert(slots[2] == -1);
    assert(slots[3] == 2); /* Battery fills row 0 col 2 */

    /* Developer enabled -> packed with no holes. */
    vis[14] = true;
    int n2 = muse_hc_assign_slots(vis, N, slots);
    assert(n2 == 17);
    assert_no_holes(slots, N, 17);
    assert(slots[14] == 13);

    /* Watch face becomes available -> inserts at slot 2, shifts rest cleanly. */
    vis[2] = true;
    int n3 = muse_hc_assign_slots(vis, N, slots);
    assert(n3 == 18);
    assert_no_holes(slots, N, 18);
    assert(slots[2] == 2);
    assert(slots[3] == 3);

    /* Run apps -> Apps appears contiguously. */
    vis[18] = true;
    int n4 = muse_hc_assign_slots(vis, N, slots);
    assert(n4 == 19);
    assert_no_holes(slots, N, 19);
    assert(slots[18] == 18);

    /* Vertical-only bounds across all panel sizes and item counts. */
    const int sizes[] = { 466, 412, 360, 240 };
    for (int s = 0; s < 4; s++) {
        muse_hc_geom_t g;
        muse_hc_geom_init(&g, sizes[s], sizes[s]);
        double R = sizes[s] / 2.0;
        double br = g.bubble_px / 2.0;

        for (int vis_n = 1; vis_n <= MUSE_HC_MAX_SLOTS; vis_n++) {
            muse_hc_bounds_t b;
            muse_hc_compute_bounds(&g, vis_n, &b);

            /* Canvas width == screen width; zero horizontal scroll; starts at top (0, 0). */
            assert(b.content_w == g.screen_w);
            assert(b.max_scroll_x == 0);
            assert(b.init_scroll_x == 0);
            assert(b.init_scroll_y == 0);
            assert(b.content_h >= g.screen_h);
            assert(b.max_scroll_y == b.content_h - g.screen_h);

            /* At scroll_y = 0, every bubble in the FIRST row sits fully inside the circle. */
            int first_row_n = vis_n < 3 ? vis_n : 3;
            for (int i = 0; i < first_row_n; i++) {
                int cx, cy;
                muse_hc_slot_pos(&g, i, &cx, &cy);
                double dx = cx;
                double dy = (b.origin_y + cy - 0) - R;
                assert(hypot(dx, dy) + br <= R);
            }

            /* At scroll_y = max_scroll_y, every bubble in the LAST row sits fully inside the circle. */
            int last_row, last_col, last_len;
            muse_hc_slot_row_col(vis_n - 1, &last_row, &last_col, &last_len);
            for (int i = 0; i < vis_n; i++) {
                int r, c, rl;
                muse_hc_slot_row_col(i, &r, &c, &rl);
                if (r == last_row) {
                    int cx, cy;
                    muse_hc_slot_pos(&g, i, &cx, &cy);
                    double dx = cx;
                    double dy = (b.origin_y + cy - b.max_scroll_y) - R;
                    assert(hypot(dx, dy) + br <= R);
                }
            }

            /* Every bubble centre can be scrolled fully inside the panel circle at some y in [0, max_scroll_y]. */
            for (int i = 0; i < vis_n; i++) {
                int cx, cy;
                muse_hc_slot_pos(&g, i, &cx, &cy);
                int target_sy = b.origin_y + cy - (int)R;
                int sy = muse_hc_clamp(target_sy, 0, b.max_scroll_y);
                double dx = cx;
                double dy = (b.origin_y + cy - sy) - R;
                assert(hypot(dx, dy) + br <= R);
            }
        }
    }
    return 0;
}
""")

    def test_round_gating_and_tap_suppression(self):
        self._run_c(r"""
int main(void) {
    /* Round-only gating. */
    assert(muse_hc_enabled_for_board(true));
    assert(!muse_hc_enabled_for_board(false));

    /* Tap vs drag suppression. */
    assert(muse_hc_tap_allowed(100, 100, 100, 100, false));
    assert(muse_hc_tap_allowed(100, 100, 110, 90, false));   /* exactly at threshold */
    assert(!muse_hc_tap_allowed(100, 100, 111, 100, false));  /* dragged X */
    assert(!muse_hc_tap_allowed(100, 100, 100, 89, false));  /* dragged Y */
    assert(!muse_hc_tap_allowed(100, 100, 100, 100, true));  /* canvas scrolled */
    assert(!muse_hc_tap_allowed(100, 100, 102, 101, true));  /* scroll even with small delta */
    return 0;
}
""")

    def test_colors_config_and_wiring(self):
        hc = HC_HEADER.read_text()
        self.assertNotIn("edge_swipe", hc)
        self.assertNotIn("is_edge_touch", hc)

        expected_colors = {
            "SOUND": "0x7c3aed",
            "DISPLAY": "0xf59e0b",
            "WATCH_FACE": "0xdb2777",
            "BATTERY": "0x22c55e",
            "WIFI": "0x06b6d4",
            "BLUETOOTH": "0x2563eb",
            "TALK": "0x14b8a6",
            "APPEARANCE": "0x0ea5e9",
            "AVATAR": "0xec4899",
            "PASSCODE": "0x64748b",
            "MUSE": "0x8b5cf6",
            "ABOUT": "0x475569",
            "POWER": "0xef4444",
            "RESTART": "0xf97316",
            "LOCK": "0x6d28d9",
            "DEVELOPER": "0x334155",
            "CALCULATOR": "0x4f46e5",
            "CURRENCY": "0x047857",
        }
        for key, hexval in expected_colors.items():
            self.assertIn(f"#define MUSE_HC_COLOR_{key}", hc)
            self.assertIn(hexval, hc)

        pam_cfg = (ROOT / "devices/sdkconfig.pam-puck").read_text()
        self.assertIn("CONFIG_LV_FONT_MONTSERRAT_12=y", pam_cfg)
        self.assertIn("CONFIG_MUSE_HONEYCOMB_ICONS=y", pam_cfg)
        muse_cfg = (ROOT / "devices/sdkconfig.muse").read_text()
        self.assertNotIn("CONFIG_LV_FONT_MONTSERRAT_12=y", muse_cfg)

        settings_ui = (ROOT / "components/muse/muse_settings_ui.c").read_text()
        self.assertIn("if (muse_hc_enabled_for_board(muse_board->round))", settings_ui)
        self.assertIn("lv_obj_set_scroll_dir(c, LV_DIR_VER);", settings_ui)
        self.assertNotIn("LV_DIR_ALL", settings_ui)
        self.assertNotIn("LV_OBJ_FLAG_SCROLL_CHAIN_HOR", settings_ui.split("build_home_honeycomb(")[1].split("build_home(")[0].replace("SCROLL_CHAIN_HOR (", ""))
        self.assertNotIn("lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLL_CHAIN_HOR", settings_ui)
        self.assertIn("lv_obj_set_style_text_opa(sub, 217, 0);", settings_ui)
        self.assertIn("on_power_row", settings_ui)
        self.assertIn("on_restart_row", settings_ui)
        self.assertIn("hc_reflow();", settings_ui)
        self.assertNotIn("muse_settings_ui_edge_swipe_only", settings_ui)
        self.assertNotIn("muse_settings_ui_set_canvas_scroll", settings_ui)
        # Honeycomb home has no "Settings" title header (list path keeps page(tile, "Settings", ...)).
        hc_fn = settings_ui[
            settings_ui.index("static void build_home_honeycomb("):settings_ui.index("static void build_home(")
        ]
        self.assertNotIn('"Settings"', hc_fn)

        # Verify row-wise item priority order matches the 3/2 spec.
        # CONFIG_MUSE_PAM_BUILTIN_APPS sits in an #elif branch of
        # CONFIG_MUSE_APP_VIEW so Calculator/Currency replace Apps directly.
        self.assertIn("#elif CONFIG_MUSE_PAM_BUILTIN_APPS", hc_fn)
        elif_block = re.search(
            r"#elif CONFIG_MUSE_PAM_BUILTIN_APPS(.*?)#endif",
            hc_fn,
            flags=re.DOTALL,
        )
        self.assertIsNotNone(elif_block)
        pam_bubbles = re.findall(
            r'hc_bubble\(([^,]+),\s*"([^"]+)",\s*([^,]+),\s*"([^"]+)",\s*[^,]+,\s*on_nav,\s*\(void \*\)&([A-Z]+)\)',
            elif_block.group(1),
        )
        self.assertEqual(pam_bubbles, [
            ("MUSE_ICON_COUNT", "( )", "MUSE_HC_COLOR_CALCULATOR", "Calculator", "CALC"),
            ("MUSE_ICON_COUNT", "FX", "MUSE_HC_COLOR_CURRENCY", "Currency", "CURRENCY"),
        ])
        self.assertNotIn("MUSE_ICON_APPS", elif_block.group(1))
        self.assertNotIn("&APPS", elif_block.group(1))

        # Calculator and Currency back/swipe straight to Settings honeycomb (parent NULL).
        self.assertIn("static const page_t CALC = { &s_pam_calc, build_pam_calc_page, NULL };", settings_ui)
        self.assertIn("static const page_t CURRENCY = { &s_pam_curr, build_pam_curr_page, NULL };", settings_ui)
        open_fn = settings_ui[
            settings_ui.index("void muse_settings_ui_open("):settings_ui.index("void muse_settings_ui_go_home(")
        ]
        self.assertIn('{ "apps", &APPS }', open_fn)
        self.assertIn('open_page(name[1] == \'a\' ? &CALC : &CURRENCY);', open_fn)
        self.assertNotIn('open_page(&APPS);\n        open_page(name[1]', open_fn)

        hc_no_elif = re.sub(
            r"#elif CONFIG_MUSE_PAM_BUILTIN_APPS.*?(?=#endif)",
            "",
            hc_fn,
            flags=re.DOTALL,
        )
        titles = re.findall(r'hc_bubble\([^,]+,\s*[^,]+,\s*[^,]+,\s*"([^"]+)"', hc_no_elif)
        self.assertEqual(titles, [
            "Sound", "Display", "Watch face",
            "Battery", "Wi-Fi",
            "Bluetooth", "Talk", "Appearance",
            "Avatar", "Passcode",
            "Muse", "About", "Power off",
            "Restart", "Lock", "Developer",
            "Live call", "Chat", "Run apps", "Apps", "Phone camera", "Weather", "WeatherXM",
        ])

        settings_h = (ROOT / "components/muse/muse_settings_ui.h").read_text()
        self.assertNotIn("muse_settings_ui_edge_swipe_only", settings_h)
        self.assertNotIn("muse_settings_ui_set_canvas_scroll", settings_h)

        muse_ui = (ROOT / "components/muse/muse_ui.c").read_text()
        self.assertNotIn("muse_settings_ui_edge_swipe_only", muse_ui)
        self.assertNotIn("muse_settings_ui_set_canvas_scroll", muse_ui)
        self.assertNotIn("s_edge_swipe_armed", muse_ui)
        self.assertNotIn("muse_hc_is_edge_touch", muse_ui)
        self.assertIn("s_swipe_enabled = (!page || !subpage) && !muse_home_holding() && !call && !locked;", muse_ui)

        gen_hdr = (ROOT / "components/muse/muse_icons_honeycomb_gen.h").read_text()
        self.assertIn("gen_ui_assets.py --honeycomb-icons", gen_hdr)
        masks = re.findall(r"static const uint8_t muse_hc_icon_([a-z0-9_]+)_54\[54 \* 54\]", gen_hdr)
        for icon in (
            "volume_up", "display", "battery", "wifi", "bluetooth", "mic", "lock",
            "home", "info", "power", "refresh", "developer", "palette", "avatar",
            "call", "chat", "apps", "videocam",
        ):
            self.assertIn(icon, masks)


if __name__ == "__main__":
    unittest.main()
