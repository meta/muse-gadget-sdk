// SPDX-License-Identifier: Apache-2.0
#include "muse_rotation.h"
#include <assert.h>
#include <stdio.h>

static void assert_xy(muse_xy_t got, int ex, int ey)
{
    if (got.x != ex || got.y != ey) {
        fprintf(stderr, "FAIL: got (%d, %d), expected (%d, %d)\n", got.x, got.y, ex, ey);
        assert(0);
    }
}

static void assert_rot(muse_co5300_rot_t got, bool swap, bool mx, bool my, int gx, int gy)
{
    assert(got.swap_xy == swap);
    assert(got.mirror_x == mx);
    assert(got.mirror_y == my);
    assert(got.gap_x == gx);
    assert(got.gap_y == gy);
}

int main(void)
{
    const int W = 466, H = 466, M = 465, MEM = 480, GAP = 6;

    /* 1. Hardware CO5300 MADCTL + RAM gap table matches board_m5stack_stopwatch.c
     *    ROTATIONS[] indexed by s_geom (0..3). */
    assert_rot(muse_co5300_rotation(0, W, MEM, GAP), false, false, false, 6, 0);
    assert_rot(muse_co5300_rotation(1, W, MEM, GAP), true,  true,  false, 0, 6);
    assert_rot(muse_co5300_rotation(2, W, MEM, GAP), false, true,  true,  8, 0);
    assert_rot(muse_co5300_rotation(3, W, MEM, GAP), true,  false, true,  0, 8);
    assert_rot(muse_co5300_rotation(4, W, MEM, GAP), false, false, false, 6, 0);

    /* 2. Touch corners, edges, center, and out-of-range clamps for q=0,1,2,3. */
    /* q=0: identity */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 0), 0, 0);
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 0), M, 0);
    assert_xy(muse_touch_position_clamped(0, M, W, H, 0), 0, M);
    assert_xy(muse_touch_position_clamped(M, M, W, H, 0), M, M);
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 0), 233, 233);
    assert_xy(muse_touch_position_clamped(466, -1, W, H, 0), M, 0);

    /* q=1: UI 90 deg CW (puck turned 90 deg CCW -> 1.75C buttons on TOP).
     * Transform: (x, y) -> (y, 465 - x). */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 1), 0, M);       /* phys top-left -> UI bottom-left */
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 1), 0, 0);       /* phys top-right -> UI top-left */
    assert_xy(muse_touch_position_clamped(0, M, W, H, 1), M, M);       /* phys bottom-left -> UI bottom-right */
    assert_xy(muse_touch_position_clamped(M, M, W, H, 1), M, 0);       /* phys bottom-right -> UI top-right */
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 1), 233, 232);
    assert_xy(muse_touch_position_clamped(465, 233, W, H, 1), 233, 0); /* buttons edge (3h) -> UI TOP (12h) */
    assert_xy(muse_touch_position_clamped(0, 233, W, H, 1), 233, 465); /* left edge (9h) -> UI BOTTOM (6h) */
    assert_xy(muse_touch_position_clamped(233, 0, W, H, 1), 0, 232);   /* top edge (12h) -> UI LEFT (9h) */
    assert_xy(muse_touch_position_clamped(233, 465, W, H, 1), 465, 232); /* bot edge (6h) -> UI RIGHT (3h) */
    /* esp_lcd_touch mirror_x/y can emit 466 when raw coord is 0: must clamp cleanly to [0, 465]. */
    assert_xy(muse_touch_position_clamped(466, 0, W, H, 1), 0, 0);
    assert_xy(muse_touch_position_clamped(-3, 466, W, H, 1), M, M);

    /* q=2: UI 180 deg. Transform: (x, y) -> (465 - x, 465 - y). */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 2), M, M);
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 2), 0, M);
    assert_xy(muse_touch_position_clamped(0, M, W, H, 2), M, 0);
    assert_xy(muse_touch_position_clamped(M, M, W, H, 2), 0, 0);
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 2), 232, 232);

    /* q=3: UI 90 deg CCW (puck turned 90 deg CW -> 1.75C buttons on BOTTOM).
     * Transform: (x, y) -> (465 - y, x). */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 3), M, 0);       /* phys top-left -> UI top-right */
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 3), M, M);       /* phys top-right -> UI bottom-right */
    assert_xy(muse_touch_position_clamped(0, M, W, H, 3), 0, 0);       /* phys bottom-left -> UI top-left */
    assert_xy(muse_touch_position_clamped(M, M, W, H, 3), 0, M);       /* phys bottom-right -> UI bottom-left */
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 3), 232, 233);
    assert_xy(muse_touch_position_clamped(465, 233, W, H, 3), 232, 465); /* buttons edge (3h) -> UI BOTTOM (6h) */
    assert_xy(muse_touch_position_clamped(0, 233, W, H, 3), 232, 0);     /* left edge (9h) -> UI TOP (12h) */
    assert_xy(muse_touch_position_clamped(466, -1, W, H, 3), M, M);
    assert_xy(muse_touch_position_clamped(-1, 466, W, H, 3), 0, 0);

    /* 3. Center symmetry: double-applying q=1 gives q=2, q=1 then q=3 is identity. */
    for (int y = 0; y < H; y += 31) {
        for (int x = 0; x < W; x += 31) {
            muse_xy_t r1 = muse_touch_position(x, y, W, H, 1);
            muse_xy_t r2 = muse_touch_position(r1.x, r1.y, W, H, 1);
            muse_xy_t q2 = muse_touch_position(x, y, W, H, 2);
            assert_xy(r2, q2.x, q2.y);

            muse_xy_t back = muse_touch_position(r1.x, r1.y, W, H, 3);
            assert_xy(back, x, y);
        }
    }

    /* 4. Exact pixel-to-touch bijection with muse_panel_window for q=1 and q=3. */
    for (unsigned q = 1; q <= 3; q += 2) {
        for (int y = 0; y < H; y += 17) {
            for (int x = 0; x < W; x += 17) {
                muse_rect_t px = muse_panel_window((muse_rect_t){ x, y, x + 1, y + 1 }, W, H, q);
                assert(px.x2 == px.x1 + 1 && px.y2 == px.y1 + 1);
                muse_xy_t mapped = muse_touch_position(px.x1, px.y1, W, H, q);
                assert_xy(mapped, x, y);
            }
        }
    }

    /* 5. Gesture direction proof in buttons-on-top grip (q=1):
     *    In the held grip, user's RIGHT runs from phys (233, 0) to (233, 465);
     *    user's UP runs from phys (0, 233) to (465, 233). */
    muse_xy_t swipe_r0 = muse_touch_position_clamped(233, 0, W, H, 1);
    muse_xy_t swipe_r1 = muse_touch_position_clamped(233, 465, W, H, 1);
    assert(swipe_r1.x - swipe_r0.x == 465 && swipe_r1.y == swipe_r0.y);

    muse_xy_t drag_u0 = muse_touch_position_clamped(0, 233, W, H, 1);
    muse_xy_t drag_u1 = muse_touch_position_clamped(465, 233, W, H, 1);
    assert(drag_u1.x == drag_u0.x && drag_u1.y - drag_u0.y == -465);

    /* Physical 1.75C button positions relative to center:
     * PWR = (+153, -129), BOOT = (+153, +129). */
    muse_xy_t pwr_q1 = muse_inverse_vector(153, -129, 1);
    muse_xy_t boot_q1 = muse_inverse_vector(153, 129, 1);
    assert_xy(pwr_q1, -129, -153);  /* top-left in buttons-on-top grip */
    assert_xy(boot_q1, 129, -153);  /* top-right in buttons-on-top grip */

    muse_xy_t pwr_q3 = muse_inverse_vector(153, -129, 3);
    muse_xy_t boot_q3 = muse_inverse_vector(153, 129, 3);
    assert_xy(pwr_q3, 129, 153);    /* bottom-right in buttons-on-bottom grip */
    assert_xy(boot_q3, -129, 153);  /* bottom-left in buttons-on-bottom grip */

    printf("pam_ui_rotation_harness: OK\n");
    return 0;
}
