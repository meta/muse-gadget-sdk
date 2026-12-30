/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

/*
 * Equal-bubble honeycomb geometry, vertical-only alternating 3/2 row layout,
 * and tap-vs-drag suppression for the round-screen Settings home.
 *
 * Plain C with no LVGL or ESP-IDF dependency so host tests compile and verify
 * it directly.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MUSE_HC_REF_H         466
#define MUSE_HC_BUBBLE_REF    119
#define MUSE_HC_PITCH_X_REF   140
#define MUSE_HC_PITCH_Y_REF   122
#define MUSE_HC_ICON_REF       54
#define MUSE_HC_PAD_Y_REF     150
#define MUSE_HC_DRAG_THRESH    10
#define MUSE_HC_MAX_SLOTS      28

/* Bubble fill colours (mock v4 palette + harmonious extras). */
#define MUSE_HC_COLOR_SOUND        0x7c3aed
#define MUSE_HC_COLOR_DISPLAY      0xf59e0b
#define MUSE_HC_COLOR_WATCH_FACE   0xdb2777
#define MUSE_HC_COLOR_BATTERY      0x22c55e
#define MUSE_HC_COLOR_WIFI         0x06b6d4
#define MUSE_HC_COLOR_BLUETOOTH    0x2563eb
#define MUSE_HC_COLOR_TALK         0x14b8a6
#define MUSE_HC_COLOR_APPEARANCE   0x0ea5e9
#define MUSE_HC_COLOR_AVATAR       0xec4899
#define MUSE_HC_COLOR_PASSCODE     0x64748b
#define MUSE_HC_COLOR_MUSE         0x8b5cf6
#define MUSE_HC_COLOR_ABOUT        0x475569
#define MUSE_HC_COLOR_POWER        0xef4444
#define MUSE_HC_COLOR_RESTART      0xf97316
#define MUSE_HC_COLOR_LOCK         0x6d28d9
#define MUSE_HC_COLOR_DEVELOPER    0x334155
/* Harmonious extras for conditional home items outside the 15-bubble mock. */
#define MUSE_HC_COLOR_LIVE_CALL    0x10b981
#define MUSE_HC_COLOR_CHAT         0x6366f1
#define MUSE_HC_COLOR_RUN_APPS     0x0d9488
#define MUSE_HC_COLOR_APPS         0x0891b2
#define MUSE_HC_COLOR_CALCULATOR   0x4f46e5
#define MUSE_HC_COLOR_CURRENCY     0x047857
#define MUSE_HC_COLOR_CAMERA       0xe11d48
#define MUSE_HC_COLOR_WEATHER      0x0284c7
#define MUSE_HC_COLOR_WEATHERXM    0x7e22ce

typedef struct {
    int screen_w;
    int screen_h;
    int bubble_px;
    int pitch_x;
    int pitch_y;
    int icon_px;
    int pad_y;      /* vertical centre offset of first/last row from panel edge */
} muse_hc_geom_t;

typedef struct {
    int content_w;
    int content_h;
    int origin_x;       /* row centre x in canvas coordinates (screen_w / 2) */
    int origin_y;       /* row 0 centre y in canvas coordinates */
    int init_scroll_x;  /* always 0 (vertical scroll only) */
    int init_scroll_y;  /* always 0 (starts at top, row 0 fully visible) */
    int max_scroll_x;   /* always 0 (no horizontal overflow) */
    int max_scroll_y;
} muse_hc_bounds_t;

static inline int muse_hc_scale(int ref_px, int screen_h)
{
    if (screen_h <= 0) {
        return ref_px;
    }
    return (int)(((int64_t)ref_px * screen_h + MUSE_HC_REF_H / 2) / MUSE_HC_REF_H);
}

static inline void muse_hc_geom_init(muse_hc_geom_t *g, int screen_w, int screen_h)
{
    g->screen_w = screen_w;
    g->screen_h = screen_h;
    g->bubble_px = muse_hc_scale(MUSE_HC_BUBBLE_REF, screen_h);
    g->pitch_x = muse_hc_scale(MUSE_HC_PITCH_X_REF, screen_h);
    g->pitch_y = muse_hc_scale(MUSE_HC_PITCH_Y_REF, screen_h);
    g->icon_px = muse_hc_scale(MUSE_HC_ICON_REF, screen_h);
    g->pad_y = muse_hc_scale(MUSE_HC_PAD_Y_REF, screen_h);
}

/* Honeycomb home runs on round panels only; non-round boards keep the list. */
static inline bool muse_hc_enabled_for_board(bool round)
{
    return round;
}

/*
 * Alternating 3 / 2 row assignment (5 items per pair of rows):
 *   Even row (3 bubbles): x = -pitch_x, 0, +pitch_x
 *   Odd  row (2 bubbles): x = -pitch_x/2, +pitch_x/2
 *   Row y = row * pitch_y (row 0 at y = 0).
 */
static inline void muse_hc_slot_row_col(int slot_index, int *row_out, int *col_out, int *row_len_out)
{
    int pair = slot_index / 5;
    int rem = slot_index % 5;
    bool two_row = rem >= 3;
    *row_out = pair * 2 + (two_row ? 1 : 0);
    *col_out = two_row ? rem - 3 : rem;
    *row_len_out = two_row ? 2 : 3;
}

static inline void muse_hc_slot_pos(const muse_hc_geom_t *g, int slot_index, int *x, int *y)
{
    if (slot_index < 0 || slot_index >= MUSE_HC_MAX_SLOTS) {
        *x = 0;
        *y = 0;
        return;
    }
    int row, col, row_len;
    muse_hc_slot_row_col(slot_index, &row, &col, &row_len);
    int twice_x = row_len == 2 ? (2 * col - 1) : (2 * col - 2);
    *x = (g->pitch_x * twice_x) / 2;
    *y = g->pitch_y * row;
}

/*
 * Pack visible items into contiguous row-wise 3/2 slots with no holes.
 * `visible[i]` is true when item i should appear; `slot_out[i]` receives its
 * assigned slot index (or -1 when hidden). Returns the number of visible items.
 */
static inline int muse_hc_assign_slots(const bool *visible, int count, int *slot_out)
{
    int next = 0;
    for (int i = 0; i < count; i++) {
        if (visible[i] && next < MUSE_HC_MAX_SLOTS) {
            slot_out[i] = next++;
        } else {
            slot_out[i] = -1;
        }
    }
    return next;
}

/*
 * Compute vertical-only canvas dimensions and scroll limits so that:
 *   - canvas width equals screen width (zero horizontal scroll);
 *   - initial scroll (0, 0) places row 0 fully inside the top chord (pad_y);
 *   - max vertical scroll places the last row fully inside the bottom chord (pad_y).
 * If all rows fit inside screen_h, the cluster is centred vertically.
 */
static inline void muse_hc_compute_bounds(const muse_hc_geom_t *g, int visible_count,
                                          muse_hc_bounds_t *b)
{
    int count = visible_count;
    if (count > MUSE_HC_MAX_SLOTS) {
        count = MUSE_HC_MAX_SLOTS;
    }
    int max_y = 0;
    if (count > 0) {
        int last_row, last_col, last_len;
        muse_hc_slot_row_col(count - 1, &last_row, &last_col, &last_len);
        max_y = last_row * g->pitch_y;
    }

    b->origin_x = g->screen_w / 2;
    b->content_w = g->screen_w;
    b->max_scroll_x = 0;
    b->init_scroll_x = 0;

    int needed_h = max_y + 2 * g->pad_y;
    if (needed_h <= g->screen_h) {
        b->content_h = g->screen_h;
        b->origin_y = (g->screen_h - max_y) / 2;
        b->max_scroll_y = 0;
    } else {
        b->content_h = needed_h;
        b->origin_y = g->pad_y;
        b->max_scroll_y = needed_h - g->screen_h;
    }
    b->init_scroll_y = 0;
}

static inline int muse_hc_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/*
 * Tap vs drag suppression: reject a bubble click if the canvas started
 * scrolling during the press or the pointer moved past MUSE_HC_DRAG_THRESH
 * pixels on either axis.
 */
static inline bool muse_hc_tap_allowed(int x0, int y0, int x1, int y1, bool scrolled)
{
    if (scrolled) {
        return false;
    }
    int dx = x1 - x0;
    int dy = y1 - y0;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    return dx <= MUSE_HC_DRAG_THRESH && dy <= MUSE_HC_DRAG_THRESH;
}
