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
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Replies whose display text (after prepare_display's markdown-strip and
 * caption-fold) is strictly longer than 90 bytes pop full-screen on the
 * Latest Reply tile. Replies <= 90 bytes stay on the home overlay only
 * (muse_home.c holds s_caption[96] for 3 seconds).
 */
#define MUSE_FULLSCREEN_REPLY_MIN_CHARS 91u

typedef struct {
    uint32_t turn;      /* turn identity from muse_review_snapshot_t.turn */
    uint32_t epoch;     /* account epoch from muse_review_snapshot_t.epoch */
    size_t display_len; /* byte length of display text after prepare_display */
    bool available;     /* snapshot.available */
} muse_reply_pop_input_t;

typedef struct {
    bool locked;  /* passcode locked face or keypad covering */
    bool in_call; /* live call or realtime voice call active */
    bool holding; /* recording or holding to talk */
    bool on_home; /* resting on Home face (not Settings, Work Status, Latest Reply) */
    bool asleep;  /* screen asleep or dark */
} muse_reply_pop_guards_t;

typedef struct {
    bool has_seen;       /* true once last_turn / last_epoch are valid */
    uint32_t last_turn;  /* turn already handled (popped, dismissed, or blocked) */
    uint32_t last_epoch; /* account epoch for last_turn */
} muse_reply_pop_state_t;

static inline void muse_reply_pop_mark_seen(muse_reply_pop_state_t *state,
                                            uint32_t turn, uint32_t epoch)
{
    if (!state) return;
    state->has_seen = true;
    state->last_turn = turn;
    state->last_epoch = epoch;
}

static inline bool muse_reply_pop_is_seen(const muse_reply_pop_state_t *state,
                                          uint32_t turn, uint32_t epoch)
{
    return state && state->has_seen && state->last_turn == turn && state->last_epoch == epoch;
}

/*
 * Decide whether a reply should auto-pop the Latest Reply tile full-screen.
 * Once a turn crosses MUSE_FULLSCREEN_REPLY_MIN_CHARS, it is marked seen
 * whether it pops or a guard blocks it, so streaming chunks of the same turn
 * never re-pop after dismiss and never surprise-jump later when a guard clears.
 * A new turn (or new epoch) re-arms the pop.
 */
static inline bool muse_reply_pop_should_open(muse_reply_pop_state_t *state,
                                              const muse_reply_pop_input_t *in,
                                              const muse_reply_pop_guards_t *guards)
{
    if (!state || !in || !guards || !in->available) return false;
    if (in->display_len < MUSE_FULLSCREEN_REPLY_MIN_CHARS) return false;
    if (muse_reply_pop_is_seen(state, in->turn, in->epoch)) return false;
    muse_reply_pop_mark_seen(state, in->turn, in->epoch);
    if (guards->locked || guards->in_call || guards->holding || !guards->on_home || guards->asleep) {
        return false;
    }
    return true;
}

#ifdef __cplusplus
}
#endif
