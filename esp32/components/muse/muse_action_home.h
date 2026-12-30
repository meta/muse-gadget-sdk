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

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure policy for Wave Charm (CONFIG_MUSE_PAM_ACTION_HOME) action-button
 * single-press navigation.
 *
 * - On the home avatar screen (including transient caption overlays on the
 *   face tile), a short press starts a realtime call as before.
 * - Off home (Work Status, Latest Reply / full-screen reply pop, Settings
 *   honeycomb, Settings sub-pages, built-in Calculator/Currency apps, drawn
 *   image overlay, option picker, or menu), a short press returns to home
 *   without starting a call.
 * - Long-press voice notes keep working everywhere.
 * - Active calls (including connecting), note recording, passcode lock,
 *   asleep/wake presses, and home touch-region taps keep their existing
 *   behavior.
 */

typedef struct {
    bool tile_is_face; /* active tileview tile is the home face tile */
    bool options_open; /* option picker overlay covers the face */
    bool image_shown;  /* drawn image overlay covers the face */
    bool menu_open;    /* non-touch button menu is open */
    bool app_covering; /* WASM app covers the face */
} muse_home_view_t;

static inline bool muse_action_home_is_home(const muse_home_view_t *v)
{
    if (!v) return true;
    return v->tile_is_face && !v->options_open && !v->image_shown &&
           !v->menu_open && !v->app_covering;
}

typedef struct {
    bool off_home;   /* press started while !muse_action_home_is_home() */
    bool is_tap;     /* short press (< HOLD_MS), not a held voice note */
    bool in_call;    /* active realtime/live call (including connecting) */
    bool recording;  /* voice note capture in progress */
    bool locked;     /* passcode lock active */
    bool asleep;     /* screen asleep/dark */
    bool wake_press; /* this press woke the screen */
    bool touch_tap;  /* tap came from the home touch hold region */
} muse_action_home_in_t;

static inline bool muse_action_home_should_go_home(const muse_action_home_in_t *in)
{
    if (!in) return false;
    if (!in->is_tap || !in->off_home) return false;
    if (in->in_call || in->recording || in->locked || in->asleep ||
        in->wake_press || in->touch_tap) {
        return false;
    }
    return true;
}

#ifdef __cplusplus
}
#endif
