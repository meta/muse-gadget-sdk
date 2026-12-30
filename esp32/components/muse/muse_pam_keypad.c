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

#include "muse_pam_keypad.h"

#include "sdkconfig.h"

#if (defined(CONFIG_MUSE_PAM_BUILTIN_APPS) && CONFIG_MUSE_PAM_BUILTIN_APPS) || \
    (defined(CONFIG_MUSE_PAM_PIN_LOCK) && CONFIG_MUSE_PAM_PIN_LOCK)

static void on_bm_draw_task(lv_event_t *e)
{
    lv_draw_task_t *task = lv_event_get_draw_task(e);
    if (!task) {
        return;
    }
    const lv_draw_dsc_base_t *base = (const lv_draw_dsc_base_t *)lv_draw_task_get_draw_dsc(task);
    if (!base || base->part != LV_PART_ITEMS) {
        return;
    }
    const muse_pam_kp_ctx_t *ctx = (const muse_pam_kp_ctx_t *)lv_event_get_user_data(e);
    if (!ctx || base->id1 >= (uint32_t)ctx->count) {
        return;
    }
    const muse_pam_kp_style_t *st = &ctx->styles[base->id1];
    lv_obj_t *bm = lv_event_get_target(e);
    bool pressed = bm && lv_obj_has_state(bm, LV_STATE_PRESSED) &&
                   lv_buttonmatrix_get_selected_button(bm) == base->id1;
    lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(task);
    if (fill) {
        fill->color = lv_color_hex(pressed ? MUSE_PAM_KP_COLOR_PRESSED : st->bg_hex);
        fill->opa = LV_OPA_COVER;
        fill->radius = 0; /* flat-top edge-to-edge cells separated by black gutters */
    }
    lv_draw_label_dsc_t *lbl = lv_draw_task_get_label_dsc(task);
    if (lbl) {
        lbl->color = lv_color_hex(st->fg_hex);
        if (st->font) {
            lbl->font = st->font;
        }
        lbl->ofs_x = st->ofs_x;
        lbl->ofs_y = st->ofs_y;
    }
}

lv_obj_t *muse_pam_keypad_create(lv_obj_t *parent, int x, int y, int w, int h,
                                 int gap_x, int gap_y,
                                 const char *const *map,
                                 const muse_pam_kp_ctx_t *style_ctx,
                                 lv_event_cb_t on_value_changed)
{
    lv_obj_t *bm = lv_buttonmatrix_create(parent);
    lv_obj_remove_style_all(bm);
    lv_obj_set_pos(bm, x, y);
    lv_obj_set_size(bm, w, h);
    /* Pure-black gutters between flat rectangular cells. */
    lv_obj_set_style_bg_color(bm, lv_color_hex(MUSE_PAM_KP_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(bm, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(bm, 0, 0);
    lv_obj_set_style_pad_column(bm, gap_x, 0);
    lv_obj_set_style_pad_row(bm, gap_y, 0);

    lv_obj_set_style_bg_color(bm, lv_color_hex(MUSE_PAM_KP_COLOR_KEY), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(bm, lv_color_hex(MUSE_PAM_KP_COLOR_PRESSED), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(bm, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_radius(bm, 0, LV_PART_ITEMS);
    lv_obj_set_style_text_font(bm, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_obj_set_style_text_color(bm, lv_color_hex(MUSE_PAM_KP_COLOR_TEXT), LV_PART_ITEMS);

    lv_buttonmatrix_set_map(bm, map);
    lv_buttonmatrix_set_button_ctrl_all(bm, LV_BUTTONMATRIX_CTRL_NO_REPEAT);

    lv_obj_add_flag(bm, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(bm, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(bm, on_bm_draw_task, LV_EVENT_DRAW_TASK_ADDED, (void *)style_ctx);
    lv_obj_add_event_cb(bm, on_value_changed, LV_EVENT_VALUE_CHANGED, NULL);
    return bm;
}

#endif /* CONFIG_MUSE_PAM_BUILTIN_APPS || CONFIG_MUSE_PAM_PIN_LOCK */
