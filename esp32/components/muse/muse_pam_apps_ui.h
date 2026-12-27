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
 * Native LVGL pages for Wave Charm built-in apps (CONFIG_MUSE_PAM_BUILTIN_APPS):
 *   - Apps menu (Calculator + Currency)
 *   - Calculator (4x5 touch keypad, RAM-only state across page re-entry)
 *   - Currency converter (THB / INR / USD, Frankfurter ECB rates, 6h NVS cache)
 *
 * Wired into Settings via muse_settings_ui.c page_t entries.
 */

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

lv_obj_t *muse_pam_apps_ui_build_menu(lv_obj_t *tile,
                                      lv_event_cb_t on_back,
                                      lv_event_cb_t on_gesture,
                                      lv_event_cb_t on_open_calc,
                                      lv_event_cb_t on_open_currency);

lv_obj_t *muse_pam_apps_ui_build_calc(lv_obj_t *tile,
                                      lv_event_cb_t on_back,
                                      lv_event_cb_t on_gesture);

lv_obj_t *muse_pam_apps_ui_build_currency(lv_obj_t *tile,
                                          lv_event_cb_t on_back,
                                          lv_event_cb_t on_gesture);

/* Called from muse_settings_ui_tick(true) while the Currency page is shown. */
void muse_pam_apps_ui_tick_currency(void);

/* Called from muse_settings_ui.c drop() when a page is deleted so cached
 * widget pointers are cleared immediately. */
void muse_pam_apps_ui_on_drop_calc(void);
void muse_pam_apps_ui_on_drop_currency(void);

#ifdef __cplusplus
}
#endif
