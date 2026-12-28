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

#include "mg_note_silence.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static uint32_t rms_sq(uint32_t rms)
{
    return rms * rms;
}

static void push_n(mg_note_silence_t *s, uint32_t mean_sq, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        mg_note_silence_push(s, mean_sq);
    }
}

int main(void)
{
    mg_note_silence_t s;

    /* 1. Quiet room (RMS 25-55) + one loud click ~140 ms (7 chunks) before end => silent. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(40), 40);          /* 800 ms quiet */
    mg_note_silence_push(&s, rms_sq(900)); /* click at 7th chunk before end (inside final 8) */
    push_n(&s, rms_sq(35), 6);           /* 120 ms quiet after click */
    assert(mg_note_silence_loud_chunks(&s) == 0);
    assert(mg_note_silence_is_silent(&s));

    /* Also one loud chunk just before tail (e.g. pam's quiet calibration: 1 loud chunk) => silent. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(30), 20);
    mg_note_silence_push(&s, rms_sq(500));
    push_n(&s, rms_sq(30), 20);
    assert(mg_note_silence_loud_chunks(&s) == 1);
    assert(mg_note_silence_is_silent(&s));

    /* 2. Exactly 2 loud chunks before the final 8 => silent. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(250), 2);
    push_n(&s, rms_sq(20), MG_NOTE_SILENCE_TAIL_CHUNKS);
    assert(mg_note_silence_loud_chunks(&s) == 2);
    assert(mg_note_silence_is_silent(&s));

    /* 3. Exactly 3 loud chunks before the final 8 => not silent. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(250), 3);
    push_n(&s, rms_sq(20), MG_NOTE_SILENCE_TAIL_CHUNKS);
    assert(mg_note_silence_loud_chunks(&s) == 3);
    assert(!mg_note_silence_is_silent(&s));

    /* Boundary: 3 loud chunks followed by only 7 quiet chunks leaves the 3rd in the tail => silent. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(250), 3);
    push_n(&s, rms_sq(20), MG_NOTE_SILENCE_TAIL_CHUNKS - 1);
    assert(mg_note_silence_loud_chunks(&s) == 2);
    assert(mg_note_silence_is_silent(&s));

    /* 4. Loud chunks only in the final 8 (even all 8 loud) => silent. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(30), 50);
    push_n(&s, rms_sq(2000), MG_NOTE_SILENCE_TAIL_CHUNKS);
    assert(mg_note_silence_loud_chunks(&s) == 0);
    assert(mg_note_silence_is_silent(&s));

    /* 5. Speech-like pattern: quiet pre-roll, speech bursts, quiet tail + release click => not silent. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(45), 15);
    push_n(&s, rms_sq(600), 12);
    push_n(&s, rms_sq(50), 5);
    push_n(&s, rms_sq(400), 18);
    push_n(&s, rms_sq(35), 4);
    mg_note_silence_push(&s, rms_sq(1200)); /* release click in final 8 */
    push_n(&s, rms_sq(30), 3);
    assert(mg_note_silence_loud_chunks(&s) == 30);
    assert(!mg_note_silence_is_silent(&s));

    /* 6. Short notes (<= 8 chunks): all chunks remain in the final 8-chunk tail delay line => silent. */
    mg_note_silence_reset(&s);
    assert(mg_note_silence_loud_chunks(&s) == 0);
    assert(mg_note_silence_is_silent(&s));

    for (size_t n = 1; n <= MG_NOTE_SILENCE_TAIL_CHUNKS; n++) {
        mg_note_silence_reset(&s);
        push_n(&s, rms_sq(5000), n);
        assert(mg_note_silence_loud_chunks(&s) == 0);
        assert(mg_note_silence_is_silent(&s));
    }

    /* 7. Exact threshold boundary: mean_sq == 150*150 is NOT loud; 150*150 + 1 IS loud. */
    mg_note_silence_reset(&s);
    push_n(&s, MG_NOTE_SILENCE_MEAN_SQ_THRESH, 5);
    push_n(&s, 0, MG_NOTE_SILENCE_TAIL_CHUNKS);
    assert(mg_note_silence_loud_chunks(&s) == 0);
    assert(mg_note_silence_is_silent(&s));

    mg_note_silence_reset(&s);
    push_n(&s, MG_NOTE_SILENCE_MEAN_SQ_THRESH + 1u, 3);
    push_n(&s, 0, MG_NOTE_SILENCE_TAIL_CHUNKS);
    assert(mg_note_silence_loud_chunks(&s) == 3);
    assert(!mg_note_silence_is_silent(&s));

    /* 8. Reset clears previous loud count and tail buffer. */
    mg_note_silence_reset(&s);
    push_n(&s, rms_sq(40), 10);
    assert(mg_note_silence_loud_chunks(&s) == 0);
    assert(mg_note_silence_is_silent(&s));

    puts("mg_note_silence ok");
    return 0;
}
