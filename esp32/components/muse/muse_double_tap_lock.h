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
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure state machine for Wave Charm (CONFIG_MUSE_PAM_PIN_LOCK) action-button
 * double-tap-to-lock detection. Zero ESP-IDF / LVGL dependencies so host tests
 * exercise every timing edge directly.
 *
 * Rules (owner spec, 30 Dec 2026):
 *   - First tap (< 250 ms press->release) opens a 300 ms window measured from
 *     the first tap's release timestamp.
 *   - No second press within 300 ms -> commit single-tap action (call start,
 *     go-home, wake-only, reply resume, or post-hangup idle).
 *   - Second press inside window (<= 300 ms, inclusive):
 *       * released < 250 ms  -> LOCK (both taps swallowed).
 *       * held     >= 250 ms -> VOICE NOTE (first tap discarded, zero added
 *                               latency because mic pre-roll starts on down).
 *   - Triple tap: after LOCK triggers, state resets to IDLE and subsequent
 *     presses hit the already-locked keypad guard.
 *   - In-call: first tap hangs up IMMEDIATELY (no deferral); its release still
 *     arms the 300 ms window so a quick second tap locks instead of calling.
 *   - Exceptions (never arm double-tap): pairing-confirm press, update-confirm
 *     press, already locked, active note recording, home touch-region tap.
 */

#define MUSE_DT_WINDOW_MS 300
#define MUSE_DT_HOLD_MS   250

typedef enum {
    MUSE_DT_CTX_NORMAL = 0, /* home or off-home awake */
    MUSE_DT_CTX_ASLEEP,     /* first press woke screen; single tap wakes only */
    MUSE_DT_CTX_IN_CALL,    /* first press hung up instantly */
    MUSE_DT_CTX_REPLY,      /* reply was speaking; single tap resumes */
} muse_dt_ctx_t;

typedef enum {
    MUSE_DT_IDLE = 0,
    MUSE_DT_WINDOW,     /* waiting up to window_end_ms for a second press */
    MUSE_DT_SECOND_DOWN /* second press arrived in window; awaiting release or hold */
} muse_dt_state_t;

typedef enum {
    MUSE_DT_ACT_NONE = 0,
    MUSE_DT_ACT_WAIT,          /* keep waiting */
    MUSE_DT_ACT_COMMIT_SINGLE, /* window expired; perform single-tap action */
    MUSE_DT_ACT_LOCK,          /* double-tap confirmed; lock (swallow both) */
    MUSE_DT_ACT_HOLD_NOTE,     /* second press held >= 250 ms; record voice note */
} muse_dt_action_t;

typedef struct {
    bool pairing_confirm;
    bool update_confirm;
    bool already_locked;
    bool recording;
    bool touch_tap;
} muse_dt_except_t;

typedef struct {
    muse_dt_state_t state;
    muse_dt_ctx_t ctx;
    int64_t window_end_ms;
    int64_t second_down_ms;
} muse_dt_t;

static inline bool muse_dt_eligible(const muse_dt_except_t *ex)
{
    if (!ex) return true;
    return !ex->pairing_confirm && !ex->update_confirm && !ex->already_locked &&
           !ex->recording && !ex->touch_tap;
}

static inline void muse_dt_reset(muse_dt_t *dt)
{
    if (!dt) return;
    dt->state = MUSE_DT_IDLE;
    dt->ctx = MUSE_DT_CTX_NORMAL;
    dt->window_end_ms = 0;
    dt->second_down_ms = 0;
}

/* Arm the 300 ms double-tap window on first tap release. */
static inline bool muse_dt_on_first_tap_release(muse_dt_t *dt, muse_dt_ctx_t ctx,
                                                int64_t release_ms,
                                                const muse_dt_except_t *ex)
{
    if (!dt || !muse_dt_eligible(ex)) {
        muse_dt_reset(dt);
        return false;
    }
    dt->state = MUSE_DT_WINDOW;
    dt->ctx = ctx;
    dt->window_end_ms = release_ms + MUSE_DT_WINDOW_MS;
    dt->second_down_ms = 0;
    return true;
}

/* Call when a second press-down arrives at down_ms. */
static inline muse_dt_action_t muse_dt_on_second_down(muse_dt_t *dt, int64_t down_ms)
{
    if (!dt || dt->state != MUSE_DT_WINDOW) {
        return MUSE_DT_ACT_NONE;
    }
    if (down_ms <= dt->window_end_ms) {
        dt->state = MUSE_DT_SECOND_DOWN;
        dt->second_down_ms = down_ms;
        return MUSE_DT_ACT_WAIT;
    }
    muse_dt_reset(dt);
    return MUSE_DT_ACT_COMMIT_SINGLE;
}

/* Call when the second press releases at up_ms. */
static inline muse_dt_action_t muse_dt_on_second_up(muse_dt_t *dt, int64_t up_ms)
{
    if (!dt || dt->state != MUSE_DT_SECOND_DOWN) {
        return MUSE_DT_ACT_NONE;
    }
    int64_t held_ms = up_ms - dt->second_down_ms;
    muse_dt_reset(dt);
    if (held_ms >= MUSE_DT_HOLD_MS) {
        return MUSE_DT_ACT_HOLD_NOTE;
    }
    return MUSE_DT_ACT_LOCK;
}

/* Poll timer at now_ms to commit single tap or promote held second press. */
static inline muse_dt_action_t muse_dt_tick(muse_dt_t *dt, int64_t now_ms)
{
    if (!dt) return MUSE_DT_ACT_NONE;
    if (dt->state == MUSE_DT_WINDOW) {
        if (now_ms > dt->window_end_ms) {
            muse_dt_reset(dt);
            return MUSE_DT_ACT_COMMIT_SINGLE;
        }
        return MUSE_DT_ACT_WAIT;
    }
    if (dt->state == MUSE_DT_SECOND_DOWN) {
        if (now_ms - dt->second_down_ms >= MUSE_DT_HOLD_MS) {
            muse_dt_reset(dt);
            return MUSE_DT_ACT_HOLD_NOTE;
        }
        return MUSE_DT_ACT_WAIT;
    }
    return MUSE_DT_ACT_NONE;
}

#ifdef __cplusplus
}
#endif
