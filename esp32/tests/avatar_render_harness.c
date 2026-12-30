/* Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include "muse_avatar_render.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    uint16_t src[] = {0xf800, 0x07e0, 0x001f, 0xffff, 0x1234, 0xabcd};
    muse_avatar_pixels_t image = {src, 3, 2};
    for (int size = 1; size <= 512; size += 17) {
        uint16_t *full = malloc((size_t)size * size * 2);
        uint16_t *tiled = calloc((size_t)size * size, 2);
        assert(full && tiled);
        for (int zoom = 950; zoom <= 1000; zoom += 25) {
            assert(muse_avatar_blit(&image, size, zoom, full, size, 0, size - 1, 0, size - 1));
            for (int y = 0; y < size; y += 7) {
                int end = y + 6 < size ? y + 6 : size - 1;
                for (int x = 0; x < size; x += 11) {
                    int right = x + 10 < size ? x + 10 : size - 1;
                    assert(muse_avatar_blit(&image, size, zoom, tiled + y * size + x,
                                            size, x, right, y, end));
                }
            }
            assert(!memcmp(full, tiled, (size_t)size * size * 2));
        }
        for(int filter=MUSE_AVATAR_BILINEAR;filter<=MUSE_AVATAR_FAST_SMOOTH;filter++)
        for(int zoom=900;zoom<=1000;zoom+=50) for(int offset=-32;offset<=32;offset+=32) {
            muse_avatar_transform_t transform={zoom,1000,offset,(muse_avatar_filter_t)filter};
            assert(muse_avatar_blit_transform(&image,size,&transform,0xffff,full,size,0,size-1,0,size-1));
            for(int y=0;y<size;y+=7) for(int x=0;x<size;x+=11) {
                int bottom=y+6<size?y+6:size-1,right=x+10<size?x+10:size-1;
                assert(muse_avatar_blit_transform(&image,size,&transform,0xffff,tiled+y*size+x,size,x,right,y,bottom));
            }
            assert(!memcmp(full,tiled,(size_t)size*size*2));
        }
        free(full); free(tiled);
    }
    uint16_t out[16] = {0};
    assert(muse_avatar_blit(&image, 4, 1000, out, 4, 0, 3, 0, 3));
    assert(out[0] == 0 && out[4] == 0xf800 && out[7] == 0x001f);
    assert(out[8] == 0xffff && out[11] == 0xabcd && out[15] == 0);
    assert(!muse_avatar_blit(NULL, 4, 1000, out, 4, 0, 3, 0, 3));
    assert(!muse_avatar_blit(&image, 4, 1000, out, 3, 0, 3, 0, 3));
    assert(!muse_avatar_blit(&image, 4, 1000, out, 4, -1, 3, 0, 3));
    assert(!muse_avatar_blit(&image, 4, 1000, out, 4, 0, 4, 0, 3));
    assert(!muse_avatar_blit(&image, 4, 1001, out, 4, 0, 3, 0, 3));
    uint16_t two[]={0xf800,0x001f};
    muse_avatar_pixels_t line={two,2,1};
    muse_avatar_transform_t transform={1000,1000,0,MUSE_AVATAR_BILINEAR};
    assert(muse_avatar_blit_transform(&line,4,&transform,0xffff,out,4,0,3,0,3));
    assert(out[4]==0xf800 && out[7]==0x001f && out[5]!=two[0] && out[5]!=two[1]);
    assert((out[5]&0xf800) && (out[5]&0x001f)); /* interpolated, rather than repeated square pixels */
    assert(two[0]==0xf800 && two[1]==0x001f); /* immutable input */
    assert(muse_avatar_blit_alpha_cover(&image,NULL,4,MUSE_AVATAR_NEAREST,0,out,4,0,3,0,3));
    assert(out[0]==0xf800 && out[3]==0x001f && out[12]==0xffff && out[15]==0xabcd);
    muse_avatar_pixels_t portrait={src,2,3};
    assert(muse_avatar_blit_alpha_cover(&portrait,NULL,4,MUSE_AVATAR_NEAREST,0,out,4,0,3,0,3));
    assert(out[0]==0xf800 && out[3]==0x07e0 && out[12]==0x1234 && out[15]==0xabcd);
    uint16_t strips[16]={0};
    assert(muse_avatar_blit_alpha_cover(&portrait,NULL,4,MUSE_AVATAR_BILINEAR,0,out,4,0,3,0,3));
    assert(muse_avatar_blit_alpha_cover(&portrait,NULL,4,MUSE_AVATAR_BILINEAR,0,strips,4,0,3,0,1));
    assert(muse_avatar_blit_alpha_cover(&portrait,NULL,4,MUSE_AVATAR_BILINEAR,0,strips+8,4,0,3,2,3));
    assert(!memcmp(out,strips,sizeof(out)));
    transform.zoom_y=899;assert(!muse_avatar_blit_transform(&line,4,&transform,0,out,4,0,3,0,3));
    transform.zoom_y=1000;transform.offset_y=33;
    assert(!muse_avatar_blit_transform(&line,4,&transform,0,out,4,0,3,0,3));

    /* Cover-fill bottom-gutter guards (static still + animated clip frames). */
    const uint16_t DARK_FG = (2u << 11) | (3u << 5) | 4u;  /* ~#140f22: must NOT be trimmed */
    const uint16_t SUBJ_FG = (20u << 11) | (16u << 5) | 28u;
    const uint16_t NOISE   = 0x0821u; /* dark H.264 black-bar noise (R=1,G=1,B=1) */

    /* 1. 466x466 dark-top still with 48 trailing black rows + noise -> shifts down, bottom row non-black. */
    {
        const int S = 466, PAD = 48;
        uint16_t *img_px = calloc((size_t)S * S, 2);
        uint16_t *full = malloc((size_t)S * S * 2);
        uint16_t *tiled = malloc((size_t)S * S * 2);
        assert(img_px && full && tiled);
        for (int y = 40; y < S - PAD; y++) {
            for (int x = 0; x < S; x++) img_px[(size_t)y * S + x] = y == S - PAD - 1 ? DARK_FG : SUBJ_FG;
        }
        /* Two stray bright pixels + H.264 noise across bottom padding must be ignored. */
        img_px[(size_t)(S - 5) * S + 10] = SUBJ_FG;
        img_px[(size_t)(S - 5) * S + 20] = SUBJ_FG;
        for (int x = 0; x < S; x++) img_px[(size_t)(S - 1) * S + x] = NOISE;

        muse_avatar_pixels_t img = { img_px, S, S };
        assert(muse_avatar_subject_bottom_row(&img, NULL) == S - PAD - 1);
        muse_avatar_cover_plan_t plan;
        assert(muse_avatar_cover_fill_plan(&img, NULL, S, &plan));
        assert(plan.w == S && plan.h == S && plan.left == 0 && plan.top == PAD);
        assert(muse_avatar_blit_alpha_cover_fill(&img, NULL, S, MUSE_AVATAR_BILINEAR, 0, full, S, 0, S - 1, 0, S - 1));
        for (int y0 = 0; y0 < S; y0 += 16) {
            int y1 = y0 + 15 < S ? y0 + 15 : S - 1;
            assert(muse_avatar_blit_alpha_cover_plan(&img, NULL, S, &plan, MUSE_AVATAR_BILINEAR, 0,
                                                     tiled + (size_t)y0 * S, S, 0, S - 1, y0, y1));
        }
        assert(!memcmp(full, tiled, (size_t)S * S * 2));
        /* Bottom row must be non-black subject (zero gutter); top rows stay clean black. */
        assert(full[(size_t)(S - 1) * S + S / 2] == DARK_FG);
        assert(full[0] == 0 && full[(size_t)(PAD - 1) * S + S / 2] == 0);
        free(img_px); free(full); free(tiled);
    }

    /* 2. 240x240 animated clip with 24 trailing black rows -> same flush bottom row (y=465). */
    {
        const int S = 240, C = 466, PAD = 24;
        uint16_t *img_px = calloc((size_t)S * S, 2);
        uint16_t *out_buf = malloc((size_t)C * C * 2);
        assert(img_px && out_buf);
        for (int y = 20; y < S - PAD; y++) {
            for (int x = 0; x < S; x++) img_px[(size_t)y * S + x] = SUBJ_FG;
        }
        muse_avatar_pixels_t img = { img_px, S, S };
        assert(muse_avatar_subject_bottom_row(&img, NULL) == S - PAD - 1);
        assert(muse_avatar_blit_alpha_cover_fill(&img, NULL, C, MUSE_AVATAR_FAST_SMOOTH, 0, out_buf, C, 0, C - 1, 0, C - 1));
        assert(out_buf[(size_t)(C - 1) * C + C / 2] == SUBJ_FG);
        assert(out_buf[0] == 0);
        free(img_px); free(out_buf);
    }

    /* 3. Non-black top edge + 40 trailing black rows -> zooms to fill both top and bottom. */
    {
        const int S = 466, PAD = 40;
        uint16_t *img_px = calloc((size_t)S * S, 2);
        uint16_t *out_buf = malloc((size_t)S * S * 2);
        assert(img_px && out_buf);
        for (int y = 0; y < S - PAD; y++) {
            for (int x = 0; x < S; x++) img_px[(size_t)y * S + x] = SUBJ_FG;
        }
        muse_avatar_pixels_t img = { img_px, S, S };
        muse_avatar_cover_plan_t plan;
        assert(muse_avatar_cover_fill_plan(&img, NULL, S, &plan));
        assert(plan.top == 0 && plan.h > S && plan.left < 0);
        assert(muse_avatar_blit_alpha_cover_fill(&img, NULL, S, MUSE_AVATAR_BILINEAR, 0, out_buf, S, 0, S - 1, 0, S - 1));
        assert(out_buf[S / 2] == SUBJ_FG);
        assert(out_buf[(size_t)(S - 1) * S + S / 2] == SUBJ_FG);
        free(img_px); free(out_buf);
    }

    /* 4. Excessive black padding is clamped to 25% shift; all-black image is a safe no-op. */
    {
        const int S = 200;
        uint16_t *img_px = calloc((size_t)S * S, 2);
        assert(img_px);
        muse_avatar_pixels_t blank = { img_px, S, S };
        assert(muse_avatar_subject_bottom_row(&blank, NULL) == S - 1);
        muse_avatar_cover_plan_t plan;
        assert(muse_avatar_cover_fill_plan(&blank, NULL, 466, &plan));
        assert(plan.top == 0 && plan.w == 466 && plan.h == 466);

        for (int x = 0; x < S; x++) img_px[(size_t)50 * S + x] = SUBJ_FG;
        assert(muse_avatar_subject_bottom_row(&blank, NULL) == 50);
        assert(muse_avatar_cover_fill_plan(&blank, NULL, 466, &plan));
        assert(plan.top == 466 / 4);
        free(img_px);
    }

    puts("avatar renderer: contain fit, colors, strip equivalence, cover-fill bottom guard, bounds passed");
}
