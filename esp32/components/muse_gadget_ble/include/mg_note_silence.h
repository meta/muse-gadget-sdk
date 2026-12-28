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
 * Silence gate for push-to-talk voice notes. Feeds each 20 ms chunk's mean
 * square (sum of squares / samples) through a delay line of the final 8
 * chunks (160 ms) so release clicks and tail noise never count. A chunk counts
 * as loud when RMS > 150 (mean_sq > 150 * 150). A note is silent iff fewer
 * than 3 loud chunks were counted before the final 8-chunk tail.
 *
 * Notes of 8 chunks or fewer have every chunk still inside the tail delay
 * line, so counted loud chunks is 0 and they classify as silent.
 * Portable: no IDF, no allocation, O(1) per chunk.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MG_NOTE_SILENCE_RMS_THRESH      150u
#define MG_NOTE_SILENCE_MEAN_SQ_THRESH  (MG_NOTE_SILENCE_RMS_THRESH * MG_NOTE_SILENCE_RMS_THRESH)
#define MG_NOTE_SILENCE_TAIL_CHUNKS     8u   /* 160 ms at 20 ms/chunk */
#define MG_NOTE_SILENCE_MIN_LOUD_CHUNKS 3u

typedef struct {
    bool tail[MG_NOTE_SILENCE_TAIL_CHUNKS];   /* last 8 chunks' loud flag (delay line) */
    uint8_t at;                               /* next slot in tail ring */
    uint8_t fill;                             /* chunks currently buffered (0..TAIL) */
    uint32_t loud_chunks;                     /* loud chunks evicted before final 8 */
} mg_note_silence_t;

static inline void mg_note_silence_reset(mg_note_silence_t *s)
{
    for (size_t i = 0; i < MG_NOTE_SILENCE_TAIL_CHUNKS; i++) {
        s->tail[i] = false;
    }
    s->at = 0;
    s->fill = 0;
    s->loud_chunks = 0;
}

/* One 20 ms chunk's mean square (sum of squares / samples). */
static inline void mg_note_silence_push(mg_note_silence_t *s, uint32_t mean_sq)
{
    bool loud = mean_sq > MG_NOTE_SILENCE_MEAN_SQ_THRESH;
    if (s->fill == MG_NOTE_SILENCE_TAIL_CHUNKS) {
        if (s->tail[s->at]) {
            s->loud_chunks++;
        }
    } else {
        s->fill++;
    }
    s->tail[s->at] = loud;
    s->at = (uint8_t)((s->at + 1u) % MG_NOTE_SILENCE_TAIL_CHUNKS);
}

static inline uint32_t mg_note_silence_loud_chunks(const mg_note_silence_t *s)
{
    return s->loud_chunks;
}

static inline bool mg_note_silence_is_silent(const mg_note_silence_t *s)
{
    return s->loud_chunks < MG_NOTE_SILENCE_MIN_LOUD_CHUNKS;
}
