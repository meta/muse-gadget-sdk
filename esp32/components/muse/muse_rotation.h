// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* Clockwise quarter turns from logical UI to glass. Quarter turns are
 * allowed only on a square. Pixel rectangles have exclusive right/bottom. */
enum { MUSE_ROTATE_AUTO = 4 };
typedef struct { int x, y; } muse_xy_t;
typedef struct { int x1, y1, x2, y2; } muse_rect_t;

static inline muse_xy_t muse_inverse_vector(int x, int y, unsigned q)
{
    switch (q) {
    case 1: return (muse_xy_t){ y, -x };
    case 2: return (muse_xy_t){ -x, -y };
    case 3: return (muse_xy_t){ -y, x };
    default: return (muse_xy_t){ x, y };
    }
}

static inline muse_xy_t muse_touch_position(int x, int y, int w, int h, unsigned q)
{
    if (q == 1 || q == 2) x = w - 1 - x;
    if (q == 2 || q == 3) y = h - 1 - y;
    return q & 1 ? (muse_xy_t){ y, x } : (muse_xy_t){ x, y };
}

static inline muse_xy_t muse_touch_position_clamped(int x, int y, int w, int h, unsigned q)
{
    if (x < 0) x = 0;
    else if (x >= w) x = w - 1;
    if (y < 0) y = 0;
    else if (y >= h) y = h - 1;
    return muse_touch_position(x, y, w, h, q);
}

typedef struct {
    bool swap_xy;
    bool mirror_x;
    bool mirror_y;
    int gap_x;
    int gap_y;
} muse_co5300_rot_t;

/* Hardware MADCTL + panel RAM gap for a square CO5300 panel (480-col RAM,
 * upright_gap_x = 6 on 466x466), indexed by touch/UI turn q (0..3):
 *   q=0: MADCTL 0x00,         gap (6, 0)  -- normal (buttons right on 1.75C)
 *   q=1: MADCTL 0x60 (MV|MX), gap (0, 6)  -- UI 90 CW  (puck 90 CCW, buttons top)
 *   q=2: MADCTL 0xC0 (MX|MY), gap (8, 0)  -- UI 180
 *   q=3: MADCTL 0xA0 (MV|MY), gap (0, 8)  -- UI 90 CCW (puck 90 CW, buttons bottom)
 * Matches board_m5stack_stopwatch.c ROTATIONS[] indexed by s_geom. */
static inline muse_co5300_rot_t muse_co5300_rotation(unsigned q, int res, int mem_cols, int upright_gap_x)
{
    int opp_gap = mem_cols - res - upright_gap_x;
    switch (q & 3u) {
    case 1: return (muse_co5300_rot_t){ true,  true,  false, 0, upright_gap_x };
    case 2: return (muse_co5300_rot_t){ false, true,  true,  opp_gap, 0 };
    case 3: return (muse_co5300_rot_t){ true,  false, true,  0, opp_gap };
    default: return (muse_co5300_rot_t){ false, false, false, upright_gap_x, 0 };
    }
}

static inline muse_rect_t muse_panel_window(muse_rect_t a, int w, int h, unsigned q)
{
    switch (q) {
    case 1: return (muse_rect_t){w-a.y2, a.x1, w-a.y1, a.x2};
    case 2: return (muse_rect_t){w-a.x2, h-a.y2, w-a.x1, h-a.y1};
    case 3: return (muse_rect_t){a.y1, h-a.x2, a.y2, h-a.x1};
    default: return a;
    }
}

/* Rotate one DMA piece directly from the LVGL band. Each opaque pixel
 * retains the adapter's byte order. Never allocate a second frame. */
static inline void muse_rotate_piece(uint16_t *dst, const uint16_t *src,
                                     int w, int h, int first, int rows, unsigned q)
{
    if (q == 2) {
        const uint16_t *end = src + (h - first) * w;
        for (int n = rows * w; n; --n) *dst++ = *--end;
    } else {
        /* Read contiguous segments of each source row, writing to internal RAM. */
        for (int y = 0; y < h; ++y) {
            int x = q == 1 ? first : w - first - rows;
            const uint16_t *in = src + y * w + x;
            for (int i = 0; i < rows; ++i)
                dst[q == 1 ? i*h + h-1-y : (rows-1-i)*h + y] = in[i];
        }
    }
}

/* QMI8658 reports acceleration towards the upper edge at rest. Reject
 * near-flat, diagonal and non-gravity samples. */
static inline int muse_up_edge(int x, int y, int z)
{
    int64_t g2 = (int64_t)x*x + (int64_t)y*y + (int64_t)z*z;
    if (g2 < 800*800 || g2 > 1200*1200) return -1;
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (ax >= 550 && ax > ay + 180) return x > 0 ? 1 : 3;
    if (ay >= 550 && ay > ax + 180) return y > 0 ? 0 : 2;
    return -1;
}

typedef struct { int edge; uint32_t since, last; } muse_tilt_t;
static inline int muse_stable_edge(muse_tilt_t *s, int edge, uint32_t now)
{
    if (s->edge != edge || now - s->last > 250) {
        s->edge = edge;
        s->since = now;
    }
    s->last = now;
    return now - s->since >= 500 ? edge : -1;
}

static inline int muse_target_turn(int edge, int upright, int mode, bool round_face)
{
    int q = mode == MUSE_ROTATE_AUTO ? (edge < 0 ? -1 : (edge - upright + 4) % 4) : mode;
    return !round_face && (q & 1) ? -1 : q;
}
