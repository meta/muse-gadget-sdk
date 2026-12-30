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
 * Shared flat edge-to-edge LVGL keypad (lv_buttonmatrix) used by Calculator,
 * Currency, and the Wave Charm PIN lock screen. Pure flat cells (radius 0)
 * separated by pure-black gutters, with per-cell colour, font and label offset.
 */

#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MUSE_PAM_KP_COLOR_BG      0x000000u
#define MUSE_PAM_KP_COLOR_KEY     0x1c1c22u
#define MUSE_PAM_KP_COLOR_PRESSED 0x343440u
#define MUSE_PAM_KP_COLOR_TEXT    0xf5f4fau
#define MUSE_PAM_KP_COLOR_DANGER  0xef4444u

typedef struct {
    uint32_t bg_hex;
    uint32_t fg_hex;
    const lv_font_t *font;
    int16_t ofs_x;
    int16_t ofs_y;
} muse_pam_kp_style_t;

typedef struct {
    int count;
    const muse_pam_kp_style_t *styles;
} muse_pam_kp_ctx_t;

lv_obj_t *muse_pam_keypad_create(lv_obj_t *parent, int x, int y, int w, int h,
                                 int gap_x, int gap_y,
                                 const char *const *map,
                                 const muse_pam_kp_ctx_t *style_ctx,
                                 lv_event_cb_t on_value_changed);

#ifdef __cplusplus
}
#endif
