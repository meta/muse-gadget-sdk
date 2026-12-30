// SPDX-License-Identifier: Apache-2.0
#include "muse_avatar_render.h"
#include "muse_rotation.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* Simulate a full 4-band LVGL flush (DRAW_BUF_LINES=118, chunk=466*8*2=7456 B)
 * through muse_panel_window() + muse_rotate_piece() with native CO5300 gap (6,0).
 * Guards against bottom gutter shift, unwritten edge rows (green streak),
 * odd window coordinates, and asymmetric margins across all q=0..3. */
static void check_full_frame_bands_and_avatar_geometry(unsigned q)
{
    enum {
        W = 466,
        H = 466,
        DRAW_BUF_LINES = 118,
        CHUNK_BYTES = W * 8 * 2,
        GAP_X = 6,
        GAP_Y = 0,
        CANVAS_PX = 384,
        BIG_Y = (H - CANVAS_PX) / 2,
        CX1 = (W - CANVAS_PX) / 2,
        CY1 = H / 2 + BIG_Y - CANVAS_PX / 2,
        CX2 = CX1 + CANVAS_PX,
        CY2 = CY1 + CANVAS_PX,
        SENTINEL = 0x07E0u, /* bright green: fails loudly if any pixel is unwritten */
    };

    assert(CX1 == 41 && CX2 == 425 && W - CX2 == CX1);
    assert(CY1 == 82 && CY2 == 466 && H - CY2 == 0);

    /* Render a non-sentinel cover-blitted avatar frame (square + landscape + portrait). */
    const int dims[3][2] = { { 240, 240 }, { 320, 240 }, { 240, 320 } };
    uint16_t *canvas = malloc((size_t)CANVAS_PX * CANVAS_PX * sizeof(uint16_t));
    assert(canvas);

    for (int d = 0; d < 3; d++) {
        int sw = dims[d][0], sh = dims[d][1];
        uint16_t *src_img = malloc((size_t)sw * sh * sizeof(uint16_t));
        assert(src_img);
        for (int y = 0; y < sh; y++) {
            for (int x = 0; x < sw; x++) {
                uint16_t r = (uint16_t)((x * 31) / sw);
                uint16_t b = (uint16_t)((y * 31) / sh);
                /* Non-green, non-black pixel encoding source coords. */
                src_img[(size_t)y * sw + x] = (uint16_t)((r << 11) | (1u << 5) | b);
            }
        }
        muse_avatar_pixels_t px_img = { src_img, sw, sh };
        for (int y0 = 0; y0 < CANVAS_PX; y0 += 16) {
            int y1 = y0 + 15 < CANVAS_PX ? y0 + 15 : CANVAS_PX - 1;
            bool ok = muse_avatar_blit_alpha_cover(
                &px_img, NULL, CANVAS_PX, MUSE_AVATAR_FAST_SMOOTH,
                SENTINEL, canvas + (size_t)y0 * CANVAS_PX, CANVAS_PX,
                0, CANVAS_PX - 1, y0, y1);
            assert(ok);
        }
        free(src_img);

        /* Verify every single canvas row (including bottom row y=383) is covered (no bg/green). */
        for (int i = 0; i < CANVAS_PX * CANVAS_PX; i++) {
            assert(canvas[i] != SENTINEL);
            assert(canvas[i] != 0);
        }

        if (d > 0) continue; /* Full band transfer check once using square cover frame. */

        /* Build full logical screen initialized to black outside avatar canvas. */
        uint16_t *logical = calloc((size_t)W * H, sizeof(uint16_t));
        uint16_t *gram = malloc((size_t)W * H * sizeof(uint16_t));
        uint8_t *writes = calloc((size_t)W * H, 1);
        uint16_t *chunk = malloc(CHUNK_BYTES);
        assert(logical && gram && writes && chunk);

        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                gram[(size_t)y * W + x] = SENTINEL;
                if (x >= CX1 && x < CX2 && y >= CY1 && y < CY2) {
                    logical[(size_t)y * W + x] = canvas[(size_t)(y - CY1) * CANVAS_PX + (x - CX1)];
                }
            }
        }

        /* Flush 4 LVGL bands through muse_panel_window() + muse_rotate_piece(). */
        for (int by1 = 0; by1 < H; by1 += DRAW_BUF_LINES) {
            int by2 = by1 + DRAW_BUF_LINES < H ? by1 + DRAW_BUF_LINES : H;
            muse_rect_t p = muse_panel_window((muse_rect_t){ 0, by1, W, by2 }, W, H, q);
            assert(p.x1 >= 0 && p.x2 <= W && p.y1 >= 0 && p.y2 <= H);
            /* CO5300 requires even window boundaries. */
            assert(!((p.x1 | p.x2 | p.y1 | p.y2) & 1));
            /* Physical CASET/RASET with native BSP gap (6, 0) stays strictly in active RAM. */
            assert(p.x1 + GAP_X >= 6 && p.x2 - 1 + GAP_X <= 471);
            assert(p.y1 + GAP_Y >= 0 && p.y2 - 1 + GAP_Y <= 465);

            int bw = W, bh = by2 - by1;
            int pw = p.x2 - p.x1, ph = p.y2 - p.y1;
            size_t row_bytes = (size_t)pw * sizeof(uint16_t);
            int max_rows = (int)(CHUNK_BYTES / row_bytes) & ~1;
            assert(max_rows >= 2);
            const uint16_t *band_src = logical + (size_t)by1 * W;

            for (int first = 0; first < ph; first += max_rows) {
                int n = ph - first < max_rows ? ph - first : max_rows;
                assert((first & 1) == 0 && (n & 1) == 0);
                if (q) {
                    muse_rotate_piece(chunk, band_src, bw, bh, first, n, q);
                } else {
                    memcpy(chunk, band_src + (size_t)first * W, (size_t)n * row_bytes);
                }
                for (int dy = 0; dy < n; dy++) {
                    int py = p.y1 + first + dy;
                    for (int dx = 0; dx < pw; dx++) {
                        int px = p.x1 + dx;
                        gram[(size_t)py * W + px] = chunk[(size_t)dy * pw + dx];
                        writes[(size_t)py * W + px]++;
                    }
                }
            }
        }

        /* Every pixel of the 466x466 active window written exactly once, no green streak. */
        int av_min_x = W, av_max_x = -1, av_min_y = H, av_max_y = -1;
        for (int py = 0; py < H; py++) {
            for (int px = 0; px < W; px++) {
                assert(writes[(size_t)py * W + px] == 1);
                uint16_t got = gram[(size_t)py * W + px];
                assert(got != SENTINEL);
                muse_xy_t lp = muse_touch_position_clamped(px, py, W, H, q);
                assert(got == logical[(size_t)lp.y * W + lp.x]);
                if (got != 0) {
                    if (lp.x < av_min_x) av_min_x = lp.x;
                    if (lp.x > av_max_x) av_max_x = lp.x;
                    if (lp.y < av_min_y) av_min_y = lp.y;
                    if (lp.y > av_max_y) av_max_y = lp.y;
                }
            }
        }
        /* Pin exact avatar logical bounding box: flush bottom (465), symmetric sides (41/41). */
        assert(av_min_x == 41 && av_max_x == 424);
        assert(av_min_y == 82 && av_max_y == 465);

        free(logical);
        free(gram);
        free(writes);
        free(chunk);
    }

    free(canvas);
}

int main(void)
{
    const int W = 466, H = 466, M = 465, MEM = 480, GAP = 6;

    /* 1. Hardware CO5300 MADCTL + RAM gap table still matches board_m5stack_stopwatch.c
     *    ROTATIONS[] indexed by s_geom (0..3). (Waveshare 1.75C uses DMA-chunk band rotation.) */
    assert_rot(muse_co5300_rotation(0, W, MEM, GAP), false, false, false, 6, 0);
    assert_rot(muse_co5300_rotation(1, W, MEM, GAP), true,  true,  false, 0, 6);
    assert_rot(muse_co5300_rotation(2, W, MEM, GAP), false, true,  true,  8, 0);
    assert_rot(muse_co5300_rotation(3, W, MEM, GAP), true,  false, true,  0, 8);
    assert_rot(muse_co5300_rotation(4, W, MEM, GAP), false, false, false, 6, 0);

    /* 2. Touch corners, edges, center, and out-of-range clamps for q=0,1,2,3. */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 0), 0, 0);
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 0), M, 0);
    assert_xy(muse_touch_position_clamped(0, M, W, H, 0), 0, M);
    assert_xy(muse_touch_position_clamped(M, M, W, H, 0), M, M);
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 0), 233, 233);
    assert_xy(muse_touch_position_clamped(466, -1, W, H, 0), M, 0);

    /* q=1: UI 90 deg CW (puck turned 90 deg CCW -> 1.75C buttons on TOP). */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 1), 0, M);
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 1), 0, 0);
    assert_xy(muse_touch_position_clamped(0, M, W, H, 1), M, M);
    assert_xy(muse_touch_position_clamped(M, M, W, H, 1), M, 0);
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 1), 233, 232);
    assert_xy(muse_touch_position_clamped(465, 233, W, H, 1), 233, 0);
    assert_xy(muse_touch_position_clamped(0, 233, W, H, 1), 233, 465);
    assert_xy(muse_touch_position_clamped(233, 0, W, H, 1), 0, 232);
    assert_xy(muse_touch_position_clamped(233, 465, W, H, 1), 465, 232);
    assert_xy(muse_touch_position_clamped(466, 0, W, H, 1), 0, 0);
    assert_xy(muse_touch_position_clamped(-3, 466, W, H, 1), M, M);

    /* q=2: UI 180 deg. */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 2), M, M);
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 2), 0, M);
    assert_xy(muse_touch_position_clamped(0, M, W, H, 2), M, 0);
    assert_xy(muse_touch_position_clamped(M, M, W, H, 2), 0, 0);
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 2), 232, 232);

    /* q=3: UI 90 deg CCW (puck turned 90 deg CW -> 1.75C buttons on BOTTOM). */
    assert_xy(muse_touch_position_clamped(0, 0, W, H, 3), M, 0);
    assert_xy(muse_touch_position_clamped(M, 0, W, H, 3), M, M);
    assert_xy(muse_touch_position_clamped(0, M, W, H, 3), 0, 0);
    assert_xy(muse_touch_position_clamped(M, M, W, H, 3), 0, M);
    assert_xy(muse_touch_position_clamped(233, 233, W, H, 3), 232, 233);
    assert_xy(muse_touch_position_clamped(465, 233, W, H, 3), 232, 465);
    assert_xy(muse_touch_position_clamped(0, 233, W, H, 3), 232, 0);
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

    /* 5. Gesture direction proof in buttons-on-top grip (q=1). */
    muse_xy_t swipe_r0 = muse_touch_position_clamped(233, 0, W, H, 1);
    muse_xy_t swipe_r1 = muse_touch_position_clamped(233, 465, W, H, 1);
    assert(swipe_r1.x - swipe_r0.x == 465 && swipe_r1.y == swipe_r0.y);

    muse_xy_t drag_u0 = muse_touch_position_clamped(0, 233, W, H, 1);
    muse_xy_t drag_u1 = muse_touch_position_clamped(465, 233, W, H, 1);
    assert(drag_u1.x == drag_u0.x && drag_u1.y - drag_u0.y == -465);

    /* Physical 1.75C button positions relative to center. */
    muse_xy_t pwr_q1 = muse_inverse_vector(153, -129, 1);
    muse_xy_t boot_q1 = muse_inverse_vector(153, 129, 1);
    assert_xy(pwr_q1, -129, -153);
    assert_xy(boot_q1, 129, -153);

    muse_xy_t pwr_q3 = muse_inverse_vector(153, -129, 3);
    muse_xy_t boot_q3 = muse_inverse_vector(153, 129, 3);
    assert_xy(pwr_q3, 129, 153);
    assert_xy(boot_q3, -129, 153);

    /* 6. Full-frame DMA-chunk band rotation + avatar cover geometry guard for all q=0..3. */
    for (unsigned q = 0; q <= 3; q++) {
        check_full_frame_bands_and_avatar_geometry(q);
    }

    printf("pam_ui_rotation_harness: OK\n");
    return 0;
}
