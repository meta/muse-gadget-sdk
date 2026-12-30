# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""The voice note's mic backlog (muse_chat_session.cpp), which a held note
fills in normal use.

ESP-IDF's xStreamBufferCreateWithCaps() builds a static stream buffer, which
holds one byte less than its storage, and a send that doesn't fit writes what
does. The test cuts the buffer's size and its writer out of the source, runs
them against a fake with those semantics, and checks every sample comes out
whole and in order after the backlog has overflowed.
"""

from __future__ import annotations

import os
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FAKE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int TickType_t;
#define pdMS_TO_TICKS(ms) (ms)
typedef struct {
    uint8_t *buf;
    size_t len, head, tail;   /* len is the storage: it holds len - 1 */
} sb_t;
typedef sb_t *StreamBufferHandle_t;
static void reader_step(void);   /* the reader running while the writer waits */
static size_t used(sb_t *b) { return (b->head + b->len - b->tail) % b->len; }
static size_t space(sb_t *b) { return b->len - 1 - used(b); }
static StreamBufferHandle_t create(size_t size)
{
    sb_t *b = calloc(1, sizeof(*b));
    b->buf = malloc(size);
    b->len = size;
    return b;
}
static size_t xStreamBufferSend(sb_t *b, const void *p, size_t n, TickType_t wait)
{
    (void)wait;
    if (space(b) < n) {
        reader_step();
    }
    size_t room = space(b);
    n = n < room ? n : room;   /* FreeRTOS writes what fits */
    for (size_t i = 0; i < n; i++, b->head = (b->head + 1) % b->len) b->buf[b->head] = ((const uint8_t *)p)[i];
    return n;
}
static size_t xStreamBufferReceive(sb_t *b, void *p, size_t n, TickType_t wait)
{
    (void)wait;
    size_t have = used(b);
    n = n < have ? n : have;
    for (size_t i = 0; i < n; i++, b->tail = (b->tail + 1) % b->len) ((uint8_t *)p)[i] = b->buf[b->tail];
    return n;
}
static int16_t sample(size_t i) { return (int16_t)(i * 7919u + 13); }
"""


class PcmStreamBufferTest(unittest.TestCase):
    def setUp(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        self.cc = cc

    def run_harness(self, code: str) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / "pcm.c"
            c.write_text(code)
            exe = Path(tmp) / "pcm"
            built = subprocess.run([*self.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    @staticmethod
    def function(source: str, start: str) -> str:
        at = source.index(start)
        return source[at:source.index("\n}\n", at) + 3]

    def test_buffer_growth_preserves_audio_and_reserve(self) -> None:
        src = (ROOT / "components/muse/muse_voice.c").read_text()
        grow = self.function(src, "static bool grow_rec(")
        self.run_harness(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define REC_PSRAM_RESERVE (512 * 1024)
#define ESP_LOGI(...) ((void)started)
static int16_t *s_rec;
static size_t s_rec_n, s_rec_capacity;
static int16_t *s_growing_rec;
static size_t s_growing_capacity, s_copied_frames;
static size_t available, largest;
static size_t free_after_alloc = SIZE_MAX;
static bool playing, fail_alloc;
static unsigned drops, calls;
static bool muse_avatar_motion_playing(void) { return playing; }
static bool muse_avatar_motion_drop_frame(void) { drops++; return true; }
static size_t heap_caps_get_free_size(int caps) { (void)caps; return available; }
static size_t heap_caps_get_largest_free_block(int caps) { (void)caps; return largest; }
static int64_t esp_timer_get_time(void) { return 1; }
static void *heap_caps_malloc(size_t n, int caps) {
    (void)caps; calls++;
    if (fail_alloc) return NULL;
    if (free_after_alloc != SIZE_MAX) available = free_after_alloc;
    return malloc(n);
}
""" + grow + r"""
int main(void) {
    s_rec_capacity = 32000;
    s_rec_n = 16000;
    s_rec = malloc(s_rec_capacity * sizeof(*s_rec));
    assert(s_rec);
    for (size_t i = 0; i < s_rec_n; i++) s_rec[i] = (int16_t)i;
    available = 960000 + REC_PSRAM_RESERVE;
    largest = 960000;
    playing = true;
    assert(!grow_rec(480000) && !calls && !drops);
    playing = false;
    available--;
    assert(!grow_rec(480000) && !calls && drops == 1);
    available++;
    largest--;
    assert(!grow_rec(480000) && !calls && drops == 2);
    largest++;
    fail_alloc = true;
    assert(!grow_rec(480000) && calls == 1 && s_rec_capacity == 32000);
    fail_alloc = false;
    free_after_alloc = REC_PSRAM_RESERVE - 1;
    assert(!grow_rec(480000) && calls == 2 && !s_growing_rec);
    free_after_alloc = SIZE_MAX;
    available = 960000 + REC_PSRAM_RESERVE;
    assert(!grow_rec(480000) && calls == 3 && s_growing_rec);
    while (s_growing_rec) {
        size_t end = s_rec_n + 320;
        assert(end < s_rec_capacity);
        while (s_rec_n < end) { s_rec[s_rec_n] = (int16_t)s_rec_n; s_rec_n++; }
        grow_rec(480000);
    }
    assert(s_rec_capacity == 480000);
    for (size_t i = 0; i < s_rec_n; i++) assert(s_rec[i] == (int16_t)i);
    assert(!grow_rec(480000) && calls == 3);
    free(s_rec);
    return 0;
}
""")

    def test_segmented_note_preserves_capture_and_retry_order(self) -> None:
        src = (ROOT / "components/muse/muse_voice.c").read_text()
        feed_live = self.function(src, "static void feed_live(")
        take = self.function(src, "static void take(")
        feed_rest = self.function(src, "static feed_t feed_rest(")
        self.run_harness(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#define CONFIG_MUSE_LONG_VOICE_NOTE 1
#define HOLD_NOTES 1
#define MUSE_AUDIO_CHUNK 320
#define REC_FALLBACK_FRAMES 240000
#define STALL_US 10000000
#define ESP_LOGW(...) ((void)0)
#define MUSE_CHAT_EV_NONE 0
#define MUSE_CHAT_EV_ERROR 1
typedef int muse_chat_ev_t;
typedef enum { FED, FEED_FAILED, FEED_PRESSED } feed_t;
typedef struct { int unused; } rec_stats_t;
static int16_t first[REC_FALLBACK_FRAMES], second[REC_FALLBACK_FRAMES], received[2 * REC_FALLBACK_FRAMES];
static int16_t *s_rec = first, *s_rec_extra = second;
static size_t s_rec_n, s_sent, received_n;
static bool s_live = true;
static atomic_uint s_notes_owner = 7;
static unsigned ended;
static bool rec_owner_current(void) { return true; }
static bool hands_free_off(void) { return false; }
static bool press_waiting(void) { return false; }
static void keep(rec_stats_t *st, const int16_t *pcm, size_t n) { (void)st; (void)pcm; (void)n; }
static void muse_chat_turn_cancel(void) {}
static void muse_chat_turn_end(void) { ended++; }
static void muse_chat_turn_audio(const int16_t *pcm, size_t frames) { (void)pcm; (void)frames; }
static int muse_chat_turn_event(char *text, size_t cap) { (void)text; (void)cap; return MUSE_CHAT_EV_NONE; }
static int64_t esp_timer_get_time(void) { return 1; }
static size_t muse_chat_turn_audio_wait(const int16_t *pcm, size_t frames, int wait) {
    (void)wait;
    if (frames > 97) frames = 97;
    memcpy(received + received_n, pcm, frames * sizeof(*pcm));
    received_n += frames;
    return frames;
}
""" + feed_live + "\n" + take + "\n" + feed_rest + r"""
int main(void) {
    rec_stats_t st = {0};
    int16_t chunk[MUSE_AUDIO_CHUNK];
    for (size_t pos = 0; pos < 2 * REC_FALLBACK_FRAMES; pos += MUSE_AUDIO_CHUNK) {
        for (size_t i = 0; i < MUSE_AUDIO_CHUNK; i++) chunk[i] = (int16_t)((pos + i) * 17 + 3);
        take(&st, chunk);
    }
    assert(s_rec_n == 2 * REC_FALLBACK_FRAMES);
    assert(feed_rest(s_rec, s_rec_extra, REC_FALLBACK_FRAMES, s_rec_n, &s_sent, false, false, 7) == FED);
    assert(received_n == s_rec_n && ended == 1);
    for (size_t i = 0; i < received_n; i++) assert(received[i] == (int16_t)(i * 17 + 3));
    received_n = 0;
    size_t replayed = 0;
    assert(feed_rest(first, second, REC_FALLBACK_FRAMES, s_rec_n, &replayed, true, false, 7) == FED);
    assert(received_n == s_rec_n && ended == 2);
    for (size_t i = 0; i < received_n; i++) assert(received[i] == (int16_t)(i * 17 + 3));
    received_n = 0;
    replayed = 0;
    assert(feed_rest(first, NULL, REC_FALLBACK_FRAMES, 320, &replayed, false, false, 7) == FED);
    assert(received_n == 320 && ended == 3);
    return 0;
}
""")

    def test_second_segment_respects_headroom_and_allocation_races(self) -> None:
        src = (ROOT / "components/muse/muse_voice.c").read_text()
        reserve = self.function(src, "static bool reserve_rec_extra(")
        self.run_harness(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define REC_FALLBACK_FRAMES 240000
#define REC_PSRAM_RESERVE (512 * 1024)
#define MAX_FRAMES 480000
#define ESP_LOGI(...) ((void)started)
#define ESP_LOGW(...) ((void)0)
static int16_t *s_rec_extra;
static size_t s_rec_capacity = REC_FALLBACK_FRAMES;
static bool s_extra_reported, playing, race, fail_alloc;
static size_t available, largest, reclaimed;
static unsigned drops;
static bool muse_avatar_motion_playing(void) { return playing; }
static bool muse_avatar_motion_drop_frame(void) {
    drops++; available += reclaimed; largest += reclaimed; reclaimed = 0; return true;
}
static size_t heap_caps_get_free_size(int caps) { (void)caps; return available; }
static size_t heap_caps_get_largest_free_block(int caps) { (void)caps; return largest; }
static int64_t esp_timer_get_time(void) { return 1; }
static void *heap_caps_malloc(size_t n, int caps) {
    (void)caps;
    if (fail_alloc) return NULL;
    available -= n + (race ? 1 : 0);
    return malloc(n);
}
""" + reserve + r"""
int main(void) {
    const size_t bytes = REC_FALLBACK_FRAMES * sizeof(int16_t);
    available = bytes + REC_PSRAM_RESERVE - 1; largest = bytes - 1;
    playing = true;
    assert(!reserve_rec_extra() && !drops && !s_rec_extra);
    playing = false;
    assert(!reserve_rec_extra() && drops == 1 && s_extra_reported);
    reclaimed = 1;
    assert(reserve_rec_extra() && drops == 2 && s_rec_extra);
    assert(available == REC_PSRAM_RESERVE && s_rec_capacity == MAX_FRAMES);
    free(s_rec_extra); s_rec_extra = NULL; s_rec_capacity = REC_FALLBACK_FRAMES;
    available = bytes + REC_PSRAM_RESERVE; largest = bytes; race = true;
    assert(!reserve_rec_extra() && !s_rec_extra && s_rec_capacity == REC_FALLBACK_FRAMES);
    available = bytes + REC_PSRAM_RESERVE; race = false; fail_alloc = true;
    assert(!reserve_rec_extra() && !s_rec_extra && s_rec_capacity == REC_FALLBACK_FRAMES);
    return 0;
}
""")

    def test_saved_note_keeps_both_segments_for_retry(self) -> None:
        src = (ROOT / "components/muse/muse_voice.c").read_text()
        hold = self.function(src, "static void hold_rec(")
        self.run_harness(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#define CONFIG_MUSE_LONG_VOICE_NOTE 1
#define CONFIG_MUSE_RESEND_NOTES 0
#define REC_FALLBACK_FRAMES 240000
#define MUSE_AUDIO_RATE 16000
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define HELD_MAX 4
#define ESP_LOGI(...) ((void)0)
typedef struct { int16_t *pcm, *extra; size_t frames; int64_t at_us; int tries; unsigned owner; } held_note_t;
static held_note_t s_held[HELD_MAX];
static int s_held_count;
static int16_t *s_rec, *s_rec_extra;
static size_t s_rec_n;
static unsigned s_rec_owner;
static bool fail_realloc;
static int64_t esp_timer_get_time(void) { return 123; }
static void *heap_caps_realloc(void *ptr, size_t n, int caps) {
    (void)caps; return fail_realloc ? NULL : realloc(ptr, n);
}
static void drop_rec(void) { free(s_rec); free(s_rec_extra); s_rec = s_rec_extra = NULL; }
static void go_idle(const char *text) { (void)text; }
static void too_short(const char *text) { (void)text; }
static void back_off(void) {}
""" + hold + r"""
int main(void) {
    s_rec = malloc(REC_FALLBACK_FRAMES * sizeof(*s_rec));
    s_rec_extra = malloc(REC_FALLBACK_FRAMES * sizeof(*s_rec_extra));
    assert(s_rec && s_rec_extra);
    s_rec[REC_FALLBACK_FRAMES - 1] = 1234;
    s_rec_extra[0] = 5678;
    int16_t *first = s_rec, *second = s_rec_extra;
    s_rec_n = REC_FALLBACK_FRAMES + 320; s_rec_owner = 17; fail_realloc = true;
    hold_rec(false);
    assert(s_held_count == 1 && !s_rec && !s_rec_extra);
    assert(s_held[0].pcm == first && s_held[0].extra == second && s_held[0].owner == 17);
    assert(s_held[0].frames == REC_FALLBACK_FRAMES + 320);
    assert(s_held[0].pcm[REC_FALLBACK_FRAMES - 1] == 1234 && s_held[0].extra[0] == 5678);
    free(s_held[0].pcm); free(s_held[0].extra);
    s_held_count = 0; fail_realloc = false;
    s_rec = malloc(REC_FALLBACK_FRAMES * sizeof(*s_rec));
    s_rec_extra = malloc(REC_FALLBACK_FRAMES * sizeof(*s_rec_extra));
    assert(s_rec && s_rec_extra);
    s_rec_n = 32000;
    hold_rec(false);
    assert(s_held_count == 1 && s_held[0].pcm && !s_held[0].extra && !s_rec_extra);
    free(s_held[0].pcm);
    return 0;
}
""")

    def test_voice_note_backlog_keeps_every_sample(self) -> None:
        # A held note fed in with feed_live()'s "what there's room for", faster
        # than the session takes it: the backlog fills, and a send that stopped
        # halfway through a sample came back one short, so the next sent that
        # half again and every byte after it was one off.
        src = (ROOT / "components/muse/muse_chat_session.cpp").read_text()
        size = re.search(r"s_in = xStreamBufferCreateWithCaps\(([^,]+),", src).group(1)
        writer = self.function(src, "extern \"C\" size_t muse_chat_turn_audio_wait(").replace("extern \"C\" ", "")
        self.run_harness(FAKE + r"""
#define IN_BYTES (16000 * 2 * 8)
static StreamBufferHandle_t s_in;
""" + writer + r"""
#define NOTE (16000 * 20)   /* 20 s, NOTE_MAX_BYTES */
static uint8_t got[NOTE * 2 + 16];
static size_t got_len;
static void reader_step(void)
{
    /* record_note() takes up to a part at a time, an even number of bytes. */
    got_len += xStreamBufferReceive(s_in, got + got_len, 6144, 0);
}
int main(void)
{
    s_in = create(""" + size + r""");
    static int16_t note[NOTE];
    for (size_t i = 0; i < NOTE; i++) note[i] = sample(i);
    for (size_t sent = 0; sent < NOTE;) sent += muse_chat_turn_audio_wait(note + sent, NOTE - sent, 0);
    got_len += xStreamBufferReceive(s_in, got + got_len, sizeof(got) - got_len, 0);
    if (got_len != sizeof(note)) return printf("%zu bytes for %zu\n", got_len, sizeof(note)), 1;
    for (size_t i = 0; i < NOTE; i++) {
        int16_t v;
        memcpy(&v, got + 2 * i, 2);
        if (v != note[i]) return printf("sample %zu of %d is wrong\n", i, NOTE), 1;
    }
    return 0;
}
""")

    def test_opus_segmented_budget_and_reserve_guard(self) -> None:
        src = (ROOT / "components/muse/muse_voice.c").read_text()
        cap_fn = self.function(src, "static size_t opus_capacity_frames(")
        alloc_fn = self.function(src, "static bool opus_alloc_next_seg(")
        store_fn = self.function(src, "static bool opus_store_chunk(")
        self.run_harness(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MUSE_AUDIO_RATE 16000
#define MG_OPUS_FRAME_SAMPLES 320
#define MUSE_OFFLINE_PACKET_BYTES 30
#define MAX_SECS 180
#define MAX_FRAMES (MUSE_AUDIO_RATE * MAX_SECS)
#define OPUS_PACKET_BYTES MUSE_OFFLINE_PACKET_BYTES
#define OPUS_SEG_SECS 30
#define OPUS_SEG_PACKETS ((OPUS_SEG_SECS * MUSE_AUDIO_RATE) / MG_OPUS_FRAME_SAMPLES)
#define OPUS_SEG_BYTES (OPUS_SEG_PACKETS * OPUS_PACKET_BYTES)
#define OPUS_SEG_COUNT ((MAX_SECS + OPUS_SEG_SECS - 1) / OPUS_SEG_SECS)
#define OPUS_NOTE_MAX_PACKETS ((MAX_SECS * MUSE_AUDIO_RATE) / MG_OPUS_FRAME_SAMPLES)
#define REC_PSRAM_RESERVE (512 * 1024)
#define ESP_LOGI(...) ((void)started)
#define ESP_LOGW(...) ((void)0)
typedef struct { uint8_t dummy; } mg_opus_enc_t;
static uint8_t *s_opus_segs[OPUS_SEG_COUNT];
static size_t s_opus_alloc_segs, s_opus_packets, s_rec_n, s_rec_capacity;
static mg_opus_enc_t s_enc_obj, *s_opus_enc = &s_enc_obj;
static bool s_opus_reported, s_opus_enc_failed, race;
static size_t available, largest, reclaimed;
static unsigned drops;
static bool muse_avatar_motion_drop_frame(void) {
    drops++;
    if (!reclaimed) return false;
    available += reclaimed; largest += reclaimed; reclaimed = 0; return true;
}
static size_t heap_caps_get_free_size(int caps) { (void)caps; return available; }
static size_t heap_caps_get_largest_free_block(int caps) { (void)caps; return largest; }
static int64_t esp_timer_get_time(void) { return 1; }
static void *heap_caps_malloc(size_t n, int caps) {
    (void)caps;
    if (n > largest || available < n) return NULL;
    available -= n + (race ? 1 : 0);
    return malloc(n);
}
static size_t mg_opus_encode_bytes(mg_opus_enc_t *e, const int16_t *pcm, uint8_t *out, size_t bytes) {
    (void)e;
    if (bytes != OPUS_PACKET_BYTES) return 0;
    uint16_t tag = (uint16_t)pcm[0];
    memset(out, 0xB8, bytes);
    out[1] = (uint8_t)(tag & 0xff);
    out[2] = (uint8_t)(tag >> 8);
    return bytes;
}
""" + cap_fn + "\n" + alloc_fn + "\n" + store_fn + r"""
int main(void) {
    /* Guard: 3-minute Opus fits in 6 x 45,000 B = 270,000 B (< 15s PCM 480 KB, << 30s PCM 960 KB). */
    assert(OPUS_SEG_COUNT == 6 && OPUS_SEG_BYTES == 45000);
    assert(OPUS_SEG_COUNT * OPUS_SEG_BYTES == 270000);
    assert(OPUS_SEG_BYTES <= 48 * 1024);

    /* Even with severely fragmented PSRAM (largest block only 48 KiB), all 180s allocates. */
    available = 270000 + REC_PSRAM_RESERVE;
    largest = 48 * 1024;
    race = false;
    for (size_t i = 0; i < OPUS_SEG_COUNT; i++) {
        assert(opus_alloc_next_seg());
    }
    assert(!opus_alloc_next_seg());
    assert(s_opus_alloc_segs == OPUS_SEG_COUNT && s_rec_capacity == MAX_FRAMES);
    assert(available == REC_PSRAM_RESERVE);

    /* Encode all 9,000 frames (180 s) across all 6 segments and verify packet order. */
    int16_t pcm[MG_OPUS_FRAME_SAMPLES];
    for (size_t p = 0; p < OPUS_NOTE_MAX_PACKETS; p++) {
        pcm[0] = (int16_t)p;
        assert(opus_store_chunk(pcm));
    }
    assert(s_opus_packets == OPUS_NOTE_MAX_PACKETS && s_rec_n == MAX_FRAMES);
    assert(!opus_store_chunk(pcm));
    for (size_t p = 0; p < OPUS_NOTE_MAX_PACKETS; p++) {
        uint8_t *q = s_opus_segs[p / OPUS_SEG_PACKETS] + (p % OPUS_SEG_PACKETS) * OPUS_PACKET_BYTES;
        uint16_t got = (uint16_t)q[1] | ((uint16_t)q[2] << 8);
        assert(got == (uint16_t)p);
    }
    for (size_t i = 0; i < OPUS_SEG_COUNT; i++) { free(s_opus_segs[i]); s_opus_segs[i] = NULL; }

    /* Reserve guard + avatar frame drop + allocation race rollback. */
    s_opus_alloc_segs = 0; s_rec_capacity = 0; s_opus_reported = false;
    available = OPUS_SEG_BYTES + REC_PSRAM_RESERVE - 1;
    largest = OPUS_SEG_BYTES - 1;
    reclaimed = 0;
    assert(!opus_alloc_next_seg() && drops == 1 && s_opus_reported && s_opus_alloc_segs == 0);
    reclaimed = 1;
    assert(opus_alloc_next_seg() && drops == 2 && s_opus_alloc_segs == 1);
    free(s_opus_segs[0]); s_opus_segs[0] = NULL; s_opus_alloc_segs = 0; s_rec_capacity = 0;
    available = OPUS_SEG_BYTES + REC_PSRAM_RESERVE; largest = OPUS_SEG_BYTES; race = true;
    assert(!opus_alloc_next_seg() && s_opus_alloc_segs == 0);
    return 0;
}
""")

    def test_opus_stream_feed_and_offline_queue_180s(self) -> None:
        src = (ROOT / "components/muse/muse_voice.c").read_text()
        pkt_at = self.function(src, "static const uint8_t *opus_pkt_at(")
        feed_rest = self.function(src, "static feed_t feed_rest_opus(")
        self.run_harness(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MG_OPUS_FRAME_SAMPLES 320
#define OPUS_PACKET_BYTES 30
#define STALL_US 10000000
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define MUSE_CHAT_EV_NONE 0
#define MUSE_CHAT_EV_ERROR 1
typedef int muse_chat_ev_t;
typedef enum { FED, FEED_FAILED, FEED_PRESSED } feed_t;
typedef struct { int dummy; } mg_opus_dec_t;
static atomic_uint s_notes_owner = 3;
static int16_t received[320 * 20];
static size_t received_n;
static unsigned ended;
static bool hands_free_off(void) { return false; }
static bool press_waiting(void) { return false; }
static void muse_chat_turn_end(void) { ended++; }
static int muse_chat_turn_event(char *text, size_t cap) { (void)text; (void)cap; return MUSE_CHAT_EV_NONE; }
static int64_t esp_timer_get_time(void) { return 1; }
static void *heap_caps_malloc(size_t n, int caps) { (void)caps; return malloc(n); }
static bool mg_opus_dec_init(mg_opus_dec_t *d) { (void)d; return true; }
static int mg_opus_decode(mg_opus_dec_t *d, const uint8_t *pkt, size_t len, int16_t *pcm, size_t cap) {
    (void)d; assert(len == OPUS_PACKET_BYTES && cap == MG_OPUS_FRAME_SAMPLES);
    uint16_t base = (uint16_t)pkt[1] | ((uint16_t)pkt[2] << 8);
    for (size_t i = 0; i < cap; i++) pcm[i] = (int16_t)(base * 1000 + i);
    return (int)cap;
}
static size_t muse_chat_turn_audio_wait(const int16_t *pcm, size_t frames, int wait) {
    (void)wait;
    if (frames > 97) frames = 97;
    memcpy(received + received_n, pcm, frames * sizeof(*pcm));
    received_n += frames;
    return frames;
}
""" + pkt_at + "\n" + feed_rest + r"""
int main(void) {
    uint8_t seg0[5 * OPUS_PACKET_BYTES], seg1[5 * OPUS_PACKET_BYTES];
    for (size_t p = 0; p < 10; p++) {
        uint8_t *q = (p < 5 ? seg0 : seg1) + (p % 5) * OPUS_PACKET_BYTES;
        memset(q, 0xB8, OPUS_PACKET_BYTES);
        q[1] = (uint8_t)(p & 0xff);
        q[2] = (uint8_t)(p >> 8);
    }
    const uint8_t *segs[2] = { seg0, seg1 };
    /* Start mid-packet (sample 123 of packet 1 = 443) and verify zero drops/duplicates. */
    size_t sent = 443;
    assert(feed_rest_opus(segs, 5, 10, 10 * 320, &sent, false, false, 3) == FED);
    assert(sent == 10 * 320 && received_n == 10 * 320 - 443 && ended == 1);
    for (size_t i = 0; i < received_n; i++) {
        size_t abs_s = 443 + i;
        assert(received[i] == (int16_t)((abs_s / 320) * 1000 + (abs_s % 320)));
    }
    /* Flat buffer (offline queue load path: seg_packets == SIZE_MAX). */
    uint8_t flat[10 * OPUS_PACKET_BYTES];
    memcpy(flat, seg0, sizeof(seg0));
    memcpy(flat + sizeof(seg0), seg1, sizeof(seg1));
    const uint8_t *flat_ptr = flat;
    received_n = 0; sent = 0;
    assert(feed_rest_opus(&flat_ptr, SIZE_MAX, 10, 10 * 320, &sent, true, false, 3) == FED);
    assert(sent == 10 * 320 && received_n == 10 * 320 && ended == 2);
    for (size_t i = 0; i < received_n; i++) {
        assert(received[i] == (int16_t)((i / 320) * 1000 + (i % 320)));
    }
    return 0;
}
""")

    def test_mg_queue_append_at_cb_180s(self) -> None:
        # Verify mg_queue_append_at_cb accepts a full 180 s Opus note (270,008 B) and round-trips segmented data.
        q_hdr = (ROOT / "components/muse_gadget_ble/mg_queue.h").read_text().replace("#pragma once", "")
        q_src = (ROOT / "components/muse_gadget_ble/mg_queue.c").read_text().replace('#include "mg_queue.h"', "")
        self.run_harness(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
""" + q_hdr + r"""
static uint8_t flash[0x1D0000];
static bool f_read(void *ctx, uint32_t off, void *buf, size_t n) {
    (void)ctx; if ((uint64_t)off + n > sizeof(flash)) return false;
    memcpy(buf, flash + off, n); return true;
}
static bool f_write(void *ctx, uint32_t off, const void *buf, size_t n) {
    (void)ctx; if ((uint64_t)off + n > sizeof(flash)) return false;
    for (size_t i = 0; i < n; i++) flash[off + i] &= ((const uint8_t *)buf)[i];
    return true;
}
static bool f_erase(void *ctx, uint32_t off, size_t n) {
    (void)ctx; if ((uint64_t)off + n > sizeof(flash)) return false;
    memset(flash + off, 0xFF, n); return true;
}
static bool seg_feed(void *ctx, uint32_t off,
                     bool (*write)(void *wctx, uint32_t off, const void *buf, size_t n),
                     void *wctx) {
    const uint8_t *const *segs = ctx;
    for (size_t s = 0; s < 6; s++) {
        if (!write(wctx, off + (uint32_t)(s * 45000), segs[s], 45000)) return false;
    }
    return true;
}
""" + "\n" + q_src + r"""
int main(void) {
    memset(flash, 0xFF, sizeof(flash));
    mg_store_t st = { .size = sizeof(flash), .sector = 4096, .read = f_read, .write = f_write, .erase = f_erase };
    mg_queue_t q;
    assert(mg_queue_mount(&q, &st));
    uint8_t *segs[6];
    for (size_t s = 0; s < 6; s++) {
        segs[s] = malloc(45000);
        memset(segs[s], (int)(0x10 + s), 45000);
    }
    const uint32_t total = 270000;
    assert(mg_queue_fits(&q, total));
    assert(mg_queue_append_at_cb(&q, 0xe7, 0, 1735540000000ULL, total, seg_feed, segs));
    assert(q.count == 1 && mg_queue_clip_unix_ms(&q, 0) == 1735540000000ULL);
    for (size_t s = 0; s < 6; s++) {
        uint8_t tmp[45000];
        assert(mg_queue_read(&q, 0, (uint32_t)(s * 45000), tmp, sizeof(tmp)));
        for (size_t i = 0; i < sizeof(tmp); i++) assert(tmp[i] == (uint8_t)(0x10 + s));
        free(segs[s]);
    }
    /* Remount verifies committed byte and header persisted cleanly. */
    assert(mg_queue_mount(&q, &st) && q.count == 1 && q.clips[0].bytes == total);
    /* Six more full 3-min notes fill the 1856 KiB partition (7 total). */
    uint8_t *segs2[6];
    for (size_t s = 0; s < 6; s++) { segs2[s] = malloc(45000); memset(segs2[s], 0x22, 45000); }
    int added = 1;
    while (mg_queue_fits(&q, total)) {
        assert(mg_queue_append_at_cb(&q, 0xe7, 0, 1735540000000ULL, total, seg_feed, segs2));
        added++;
    }
    assert(added == 7);
    for (size_t s = 0; s < 6; s++) free(segs2[s]);
    return 0;
}
""")


if __name__ == "__main__":
    unittest.main()
