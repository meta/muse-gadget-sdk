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

"""Host tests for software-AEC local talker-triggered barge-in in muse_voice.c."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / 'components/muse'
MG = ROOT / 'components/muse_gadget_ble'
DARWIN = sys.platform == 'darwin'
LINK_GC = ['-Wl,-dead_strip'] if DARWIN else ['-Wl,--gc-sections']
NO_PIE = [] if DARWIN else ['-no-pie']

FAKE_HEADERS = [
    'esp_attr.h', 'esp_err.h', 'esp_heap_caps.h', 'esp_log.h', 'esp_system.h', 'esp_timer.h',
    'esp_codec_dev.h', 'lvgl.h', 'driver/gpio.h', 'nvs.h', 'nvs_flash.h',
    'freertos/FreeRTOS.h', 'freertos/task.h', 'freertos/queue.h',
    'freertos/idf_additions.h', 'freertos/semphr.h', 'muse_restart.h', 'muse_bootguard.h',
    'muse_wdt.h', 'muse_stack.h', 'muse_local_press.h', 'muse_mirror.h',
]

HARNESS_C = r'''
#include <assert.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "muse_aec.h"
#include "muse_mic_ring.h"
#include "muse_turn_dot.h"
#include "muse_wakeword_glue.h"
#include "sdkconfig.h"

/* Log capture for mode and per-reply summary verification. */
static int full_duplex_lines, half_duplex_lines, aec_reply_lines;
static char aec_reply_logs[8][256];
static void test_logi(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (!strncmp(line, "call: full duplex (software echo cancellation", 45)) full_duplex_lines++;
    if (!strncmp(line, "call: half duplex", 17)) half_duplex_lines++;
    if (!strncmp(line, "call: aec reply:", 16)) {
        if (aec_reply_lines < 8) {
            snprintf(aec_reply_logs[aec_reply_lines], sizeof(aec_reply_logs[0]), "%s", line);
        }
        aec_reply_lines++;
    }
}
#undef ESP_LOGI
#define ESP_LOGI(tag, ...) ((void)(tag), test_logi(__VA_ARGS__))
#include "muse_voice.c"
#undef ESP_LOGI
#define ESP_LOGI(...) ((void)0)

/* ---- Minimal deterministic platform fakes ---- */
static int64_t s_clock_us;
static int s_frame;
static int s_max_frames = 250;
static bool s_ready_sent;
static bool s_speaker_on = true;
static bool s_aec_should_start = true;
static int s_aec_start_calls, s_aec_stop_calls, s_aec_feed_calls;
static int s_barge_calls;
static int s_barge_frames[8];
static bool s_flush_pending;
static int s_flush_at_frame = -1;
static int s_send_calls, s_send_zero_calls, s_send_nonzero_calls;
static int s_send_zero_audible, s_send_nonzero_audible;
static int16_t s_last_clean_amp = 0;
static int16_t s_clean_amp_now = 16;  /* ~-66 dBFS by default (below -55 dBFS floor) */
static int16_t s_mic_amp_now = 100;   /* raw mic amplitude */
static int16_t s_play_amp_now = 0;    /* speaker amplitude */
static bool s_reply_start_pending;
static char s_caption[128];
static char s_caption_after_barge[128];
static muse_voice_view_t s_view_hist[600];
static int s_mic_feed_mismatch;
static bool s_mic_sent_while_audible;
static bool s_ended_ev_sent;

/* Fake muse_aec implementation: passes one frame every pass so we can assert
 * clean silencing/passthrough on any frame deterministically. */
struct muse_aec {
    int16_t out[MUSE_AUDIO_CHUNK];
};
static struct muse_aec s_fake_aec;
muse_aec_t *muse_aec_start(void)
{
    s_aec_start_calls++;
    return s_aec_should_start ? &s_fake_aec : NULL;
}
size_t muse_aec_feed(muse_aec_t *aec, const int16_t *mic, const int16_t *played, size_t played_frames)
{
    (void)played;
    (void)played_frames;
    s_aec_feed_calls++;
    /* Verify raw mic was never ducked before reaching AEC. */
    if (aec && mic && s_mic_amp_now > 0 && mic[0] != s_mic_amp_now && mic[0] != 0) {
        s_mic_feed_mismatch++;
    }
    if (!aec) return 0;
    for (size_t i = 0; i < MUSE_AUDIO_CHUNK; i++) aec->out[i] = s_clean_amp_now;
    return MUSE_AUDIO_CHUNK;
}
int16_t *muse_aec_output(muse_aec_t *aec) { return aec ? aec->out : NULL; }
void muse_aec_stop(muse_aec_t *aec) { if (aec) s_aec_stop_calls++; }

/* Scenario callback selects per-frame mic, speaker, cleaned output, and events. */
static int s_scenario;
static void scenario_step(void)
{
    s_reply_start_pending = false;
    s_play_amp_now = 0;
    s_mic_amp_now = 10;     /* ~-70 dBFS room floor */
    s_clean_amp_now = 16;   /* ~-66 dBFS residual below -55 dBFS floor */

    if (s_scenario == 1) {
        /* Echo-only frames at learned coupling: loud reply for 4 s (frames 10..209),
         * speaker lag 6 frames (120 ms), echo at -36 dB below speaker (~-46 dBFS on -10 dBFS speaker). */
        if (s_frame >= 10 && s_frame < 210) s_play_amp_now = 10000;  /* ~-10.3 dBFS */
        if (s_frame >= 16 && s_frame < 216) s_mic_amp_now = 160;     /* ~-46.2 dBFS (echo) */
    } else if (s_scenario == 2) {
        /* Learning window: user talks loud (+20 dB over echo) strictly during first 1 s converge hold. */
        if (s_frame >= 10 && s_frame < 150) s_play_amp_now = 10000;
        if (s_frame >= 16 && s_frame < 60) s_mic_amp_now = 3200;     /* loud during learning */
        else if (s_frame >= 60 && s_frame < 156) s_mic_amp_now = 160;/* echo after learning */
    } else if (s_scenario == 3) {
        /* Talker +10 dB over prediction triggers barge-in once; re-arms for reply 2. */
        if (s_frame == 10 || s_frame == 180) s_reply_start_pending = true;
        if ((s_frame >= 10 && s_frame < 110) || (s_frame >= 180 && s_frame < 280)) {
            s_play_amp_now = 10000;
        }
        /* Reply 1: frames 10..64 learn coupling at echo=160 (~-46 dBFS).
         * Frames 75..95: talker at 1600 (~-26 dBFS, +20 dB over echo / +11 dB over pred+6). */
        if (s_frame >= 16 && s_frame < 75) s_mic_amp_now = 160;
        else if (s_frame >= 75 && s_frame < 95) {
            s_mic_amp_now = 1600;
            /* Soft cleaned speech below -55 dBFS to prove post-barge passthrough! */
            s_clean_amp_now = 26;  /* ~-62 dBFS */
        }
        /* Reply 2 (after >3 s quiet gap, wait: frames 110..180 = 1.4 s gap, so coupled already!):
         * echo frames 186..209, talker frames 210..235. */
        if (s_frame >= 186 && s_frame < 210) s_mic_amp_now = 160;
        else if (s_frame >= 210 && s_frame < 235) s_mic_amp_now = 1600;
    } else if (s_scenario == 4) {
        /* Re-arm via EV_REPLY_START while previous reply's post-flush tail is still audible. */
        if (s_frame == 10 || s_frame == 92) s_reply_start_pending = true;
        if (s_frame >= 10 && s_frame < 150) s_play_amp_now = 10000;
        if (s_frame >= 16 && s_frame < 70) s_mic_amp_now = 160;
        else if (s_frame >= 70 && s_frame < 90) s_mic_amp_now = 1600;  /* triggers reply 1 */
        else if (s_frame >= 92 && s_frame < 100) s_mic_amp_now = 160;
        else if (s_frame >= 100 && s_frame < 120) s_mic_amp_now = 1600;/* triggers reply 2 */
    } else if (s_scenario == 5) {
        /* AEC start failure fallback: exact half-duplex, no talk path. */
        if (s_frame >= 10 && s_frame < 150) s_play_amp_now = 10000;
        if (s_frame >= 16 && s_frame < 150) s_mic_amp_now = 3200;
    } else if (s_scenario == 6) {
        /* PTT unchanged: no AEC start, half duplex. */
        if (s_frame >= 10 && s_frame < 80) s_play_amp_now = 10000;
        if (s_frame >= 16 && s_frame < 80) s_mic_amp_now = 3200;
    } else if (s_scenario == 7) {
        /* Muted speaker: no audible window, no talk trigger, no reply summary log. */
        s_speaker_on = false;
        if (s_frame >= 10 && s_frame < 120) s_play_amp_now = 10000;
        if (s_frame >= 16 && s_frame < 120) s_mic_amp_now = 3200;
    } else if (s_scenario == 8) {
        /* Steady fan/wind-class broadband (~-38.3 dBFS) over a long reply: never barge. */
        if (s_frame >= 10 && s_frame < 250) s_play_amp_now = 10000;
        if (s_frame >= 16 && s_frame < 70) s_mic_amp_now = 160;    /* speaker echo while the gate teaches */
        else if (s_frame >= 70 && s_frame < 250) s_mic_amp_now = 400;
    }
}

/* Real RMS dBFS matching muse_audio.c */
float muse_audio_dbfs(const int16_t *p, size_t n)
{
    if (!n) return -100.0f;
    double acc = 0.0;
    for (size_t i = 0; i < n; i++) acc += (double)p[i] * p[i];
    double rms = sqrt(acc / n) / 32768.0;
    float db = rms > 1e-5 ? (float)(20.0 * log10(rms)) : -100.0f;
    return db < -100.0f ? -100.0f : db;
}
float muse_audio_level(const int16_t *p, size_t n)
{
    float l = (muse_audio_dbfs(p, n) + 54.0f) / 42.0f;
    return l < 0 ? 0 : (l > 1 ? 1 : l);
}

int64_t esp_timer_get_time(void) { return s_clock_us; }
TickType_t xTaskGetTickCount(void) { return (TickType_t)(s_clock_us / 1000); }
void vTaskDelay(int t) { s_clock_us += (int64_t)t * 1000; }
void vTaskDelete(TaskHandle_t h) { (void)h; }
void xTaskNotifyGive(TaskHandle_t h) { (void)h; }
BaseType_t xQueueReceive(QueueHandle_t q, void *out, TickType_t t) { (void)q; (void)out; (void)t; return 0; }
BaseType_t xQueuePeek(QueueHandle_t q, void *out, TickType_t t) { (void)q; (void)out; (void)t; return 0; }
BaseType_t xQueueSend(QueueHandle_t q, const void *in, TickType_t t) { (void)q; (void)in; (void)t; return 1; }
BaseType_t xQueueSendToFront(QueueHandle_t q, const void *in, TickType_t t) { (void)q; (void)in; (void)t; return 1; }
BaseType_t xTaskCreate(void (*fn)(void *), const char *n, unsigned s, void *a, unsigned p, TaskHandle_t *h)
{ (void)fn; (void)n; (void)s; (void)a; (void)p; (void)h; return 1; }
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*fn)(void *), const char *n, unsigned s, void *a, unsigned p,
                                           TaskHandle_t *h, int c, unsigned caps)
{ (void)fn; (void)n; (void)s; (void)a; (void)p; (void)h; (void)c; (void)caps; return 1; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return NULL; }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b) { return b; }
int xSemaphoreTake(SemaphoreHandle_t m, TickType_t t) { (void)m; (void)t; return 1; }
int xSemaphoreGive(SemaphoreHandle_t m) { (void)m; return 1; }
void esp_restart(void) { abort(); }
void *heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return malloc(n); }
void *heap_caps_calloc(size_t c, size_t n, unsigned caps) { (void)caps; return calloc(c, n); }
size_t heap_caps_get_free_size(unsigned caps) { (void)caps; return 1024 * 1024; }
size_t heap_caps_get_largest_free_block(unsigned caps) { (void)caps; return 1024 * 1024; }
void muse_wdt_register(muse_wdt_user_t u, const char *n) { (void)u; (void)n; }

/* Board without hardware echo cancellation (like pam-puck / Waveshare 1.75C). */
static const muse_board_t s_board = { 0 };
const muse_board_t *muse_board = &s_board;

uint32_t muse_input_call_epoch(void) { return 0; }
void muse_input_clear_call_pending(uint32_t mark) { (void)mark; }
void muse_input_wake(const char *why) { (void)why; }
bool muse_settings_speaker_on(void) { return s_speaker_on; }
void muse_state_poke(void) {}
void muse_state_set_level(float l) { (void)l; }
void muse_state_set_progress(float p) { (void)p; }
void muse_state_set_mode(muse_mode_t m) { (void)m; }
void muse_state_wait_awake(uint32_t ms) { (void)ms; }
void muse_state_set_hint(const char *text) { (void)text; }
void muse_state_set_hint_for(const char *text, uint32_t duration_ms) { (void)text; (void)duration_ms; }
uint32_t muse_state_set_caption_owned(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_caption, sizeof(s_caption), fmt, ap);
    va_end(ap);
    return 1;
}
void muse_state_set_caption(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_caption, sizeof(s_caption), fmt, ap);
    va_end(ap);
}
bool muse_voice_call_working(void) { return false; }
void muse_voice_call_start(void) {}
void muse_voice_call_start_ptt(void) {}
void muse_voice_call_set_talking(bool held) { (void)held; }
void muse_voice_call_end(void) {}
void muse_voice_call_ptt_status(muse_voice_call_ptt_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->live = s_ready_sent;
    st->capture = false;
}
void muse_voice_call_barge_in(void)
{
    if (s_barge_calls < 8) s_barge_frames[s_barge_calls] = s_frame;
    s_barge_calls++;
    /* Session task processes barge-in and flushes on the next pass. */
    s_flush_pending = true;
    s_flush_at_frame = s_frame + 1;
}
bool muse_voice_call_audio(const int16_t *pcm, size_t n)
{
    s_send_calls++;
    s_last_clean_amp = pcm[0];
    bool zero = true;
    for (size_t i = 0; i < n; i++) {
        if (pcm[i] != 0) { zero = false; break; }
    }
    if (zero) s_send_zero_calls++;
    else s_send_nonzero_calls++;
    /* Frame 10 is the first speaker write (gate_audible turns true on frame 11). */
    if (s_play_amp_now > 0 && s_frame >= 11) {
        s_mic_sent_while_audible = true;
        if (zero) s_send_zero_audible++;
        else s_send_nonzero_audible++;
    }
    return true;
}
size_t muse_voice_call_read(int16_t *out, size_t n, bool *flushed)
{
    *flushed = false;
    if (s_flush_pending && s_frame >= s_flush_at_frame) {
        *flushed = true;
        s_flush_pending = false;
        s_flush_at_frame = -1;
        /* Stop current reply playback after flush. */
        if (s_scenario == 3 && s_frame < 180) return 0;
        if (s_scenario == 4 && s_frame < 92) return 0;
    }
    if (s_play_amp_now > 0) {
        for (size_t i = 0; i < n; i++) out[i] = s_play_amp_now;
        return n;
    }
    return 0;
}
size_t muse_voice_call_read_paced(int16_t *out, size_t n, bool *flushed)
{
    return muse_voice_call_read(out, n, flushed);
}
muse_voice_call_ev_t muse_voice_call_event_detail(char *p, size_t n, bool *local)
{
    *local = false;
    if (!s_ready_sent && s_frame >= 2) {
        s_ready_sent = true;
        return MUSE_VOICE_CALL_EV_READY;
    }
    if (s_reply_start_pending) {
        s_reply_start_pending = false;
        return MUSE_VOICE_CALL_EV_REPLY_START;
    }
    if (s_frame >= s_max_frames && !s_ended_ev_sent) {
        s_ended_ev_sent = true;
        snprintf(p, n, "Call ended");
        return MUSE_VOICE_CALL_EV_ENDED;
    }
    return MUSE_VOICE_CALL_EV_NONE;
}
esp_err_t (muse_audio_read)(int16_t *pcm, size_t n)
{
    if (s_barge_calls == 1 && s_frame == s_barge_frames[0]) {
        snprintf(s_caption_after_barge, sizeof(s_caption_after_barge), "%s", s_caption);
    }
    s_frame++;
    s_clock_us += 20000;
    scenario_step();
    if (s_frame < 600) s_view_hist[s_frame] = muse_voice_call_view();
    for (size_t i = 0; i < n; i++) pcm[i] = s_mic_amp_now;
    return ESP_OK;
}
esp_err_t (muse_audio_write)(const int16_t *pcm, size_t n) { (void)pcm; (void)n; return ESP_OK; }

/* Unused stubs referenced by non-call paths in muse_voice.c */
void muse_audio_chirp(int r) { (void)r; }
void muse_audio_beep(void) {}
void muse_audio_beep_vol(int v) { (void)v; }
void muse_audio_play_tone(int h, int m, int v) { (void)h; (void)m; (void)v; }
void muse_audio_play_vol(const int16_t *p, size_t n, int v) { (void)p; (void)n; (void)v; }
void muse_audio_play_done(void) {}
void muse_audio_write_drop(void) {}
void muse_audio_loopback_test(int v) { (void)v; }
void muse_audio_pause_for_sleep(void) {}
void muse_audio_resume_from_sleep(void) {}
bool muse_audio_playing(void) { return false; }
bool muse_wifi_connected(void) { return true; }
bool muse_wifi_ready(void) { return true; }
bool muse_chat_ready(void) { return true; }
void muse_chat_turn_begin(void) {}
void muse_chat_turn_audio(const int16_t *p, size_t n) { (void)p; (void)n; }
size_t muse_chat_turn_audio_wait(const int16_t *p, size_t n, int w) { (void)p; (void)n; (void)w; return n; }
void muse_chat_turn_end(void) {}
void muse_chat_turn_cancel(void) {}
size_t muse_chat_turn_read(int16_t *p, size_t n, int w) { (void)p; (void)n; (void)w; return 0; }
muse_chat_ev_t muse_chat_turn_event(char *p, size_t n) { (void)p; (void)n; return MUSE_CHAT_EV_NONE; }
muse_chat_fail_t muse_chat_turn_failure(void) { return MUSE_CHAT_FAIL_NONE; }
void muse_chat_note_owner(unsigned o) { (void)o; }
bool muse_chat_reply_playing(void) { return false; }
size_t muse_chat_mp3_selftest(int16_t **p) { *p = NULL; return 0; }
void muse_chat_turn_interrupt(void) {}
void muse_chat_say_done(void) {}
void muse_chat_save_reply(const char *t) { (void)t; }
bool muse_chat_last_reply(char *p, size_t n) { (void)p; (void)n; return false; }
void muse_chat_drop_reply(void) {}
bool muse_chat_waiting(void) { return false; }
void muse_chat_set_volume(int v) { (void)v; }
void muse_chat_set_volume_pct(int v) { (void)v; }
void muse_chat_set_vol_show(int v) { (void)v; }
int muse_chat_volume(void) { return 50; }
int muse_chat_volume_pct(void) { return 50; }
void muse_chat_wake_wait(void) {}
void muse_chat_wake_stop(void) {}
void muse_chat_set_vol_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_cap_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_clear_cap_cb(void) {}
void muse_chat_set_app_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_clear_app_cb(void) {}
void muse_chat_set_muted(bool m) { (void)m; }
bool muse_chat_muted(void) { return false; }
void muse_chat_set_busy(bool b) { (void)b; }
bool muse_chat_busy(void) { return false; }
void muse_chat_set_reply_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_set_vol_cb_ctx(void *c) { (void)c; }
void muse_chat_set_cap_cb_ctx(void *c) { (void)c; }
void muse_chat_set_app_cb_ctx(void *c) { (void)c; }
void muse_chat_set_reply_cb_ctx(void *c) { (void)c; }
void muse_chat_set_turn_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_turn_cb_ctx(void *c) { (void)c; }
void muse_chat_set_done_cb(void (*cb)(void)) { (void)cb; }
void muse_chat_set_done_cb_ctx(void *c) { (void)c; }
void muse_chat_set_state_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_state_cb_ctx(void *c) { (void)c; }
void muse_chat_set_text_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_set_text_cb_ctx(void *c) { (void)c; }
void muse_chat_set_audio_cb(void (*cb)(const int16_t *, size_t)) { (void)cb; }
void muse_chat_set_audio_cb_ctx(void *c) { (void)c; }
void muse_chat_set_mic_cb(void (*cb)(const int16_t *, size_t)) { (void)cb; }
void muse_chat_set_mic_cb_ctx(void *c) { (void)c; }
void muse_chat_set_err_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_set_err_cb_ctx(void *c) { (void)c; }
void muse_chat_set_level_cb(void (*cb)(float)) { (void)cb; }
void muse_chat_set_level_cb_ctx(void *c) { (void)c; }
void muse_chat_set_mode_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_mode_cb_ctx(void *c) { (void)c; }
void muse_chat_set_pin_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_set_pin_cb_ctx(void *c) { (void)c; }
void muse_chat_set_wake_cb(void (*cb)(void)) { (void)cb; }
void muse_chat_set_wake_cb_ctx(void *c) { (void)c; }
void muse_chat_set_reply_done_cb(void (*cb)(void)) { (void)cb; }
void muse_chat_set_reply_done_cb_ctx(void *c) { (void)c; }
void muse_chat_set_reply_start_cb(void (*cb)(void)) { (void)cb; }
void muse_chat_set_reply_start_cb_ctx(void *c) { (void)c; }
void muse_chat_set_turn_start_cb(void (*cb)(void)) { (void)cb; }
void muse_chat_set_turn_start_cb_ctx(void *c) { (void)c; }
void muse_chat_set_turn_end_cb(void (*cb)(void)) { (void)cb; }
void muse_chat_set_turn_end_cb_ctx(void *c) { (void)c; }
void muse_chat_set_turn_cancel_cb(void (*cb)(void)) { (void)cb; }
void muse_chat_set_turn_cancel_cb_ctx(void *c) { (void)c; }
void muse_chat_set_turn_fail_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_turn_fail_cb_ctx(void *c) { (void)c; }
void muse_chat_set_reply_text_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_set_reply_text_cb_ctx(void *c) { (void)c; }
void muse_chat_set_reply_audio_cb(void (*cb)(const int16_t *, size_t)) { (void)cb; }
void muse_chat_set_reply_audio_cb_ctx(void *c) { (void)c; }
void muse_chat_set_reply_dir_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_reply_dir_cb_ctx(void *c) { (void)c; }
void muse_chat_set_talk_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_talk_cb_ctx(void *c) { (void)c; }
void muse_chat_set_mute_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_mute_cb_ctx(void *c) { (void)c; }
void muse_chat_set_error_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_set_error_cb_ctx(void *c) { (void)c; }
void muse_chat_set_ready_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_ready_cb_ctx(void *c) { (void)c; }
void muse_chat_set_link_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_link_cb_ctx(void *c) { (void)c; }
void muse_chat_set_status_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_status_cb_ctx(void *c) { (void)c; }
void muse_chat_set_echo_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_echo_cb_ctx(void *c) { (void)c; }
void muse_chat_set_vol_show_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_vol_show_cb_ctx(void *c) { (void)c; }
void muse_chat_set_passcode_cb(void (*cb)(const char *)) { (void)cb; }
void muse_chat_set_passcode_cb_ctx(void *c) { (void)c; }
void muse_chat_set_press_cb(void (*cb)(int)) { (void)cb; }
void muse_chat_set_press_cb_ctx(void *c) { (void)c; }
void muse_chat_set_reply_start_cb(void (*cb)(void));
bool muse_state_speaking(void) { return false; }
bool muse_state_listening(void) { return false; }
bool muse_state_busy(void) { return false; }
bool muse_state_away(void) { return false; }
bool muse_state_note_waiting(void) { return false; }
bool muse_state_note_sending(void) { return false; }
bool muse_state_passcode(void) { return false; }
bool muse_state_showing(void) { return false; }
bool muse_state_muted(void) { return false; }
bool muse_state_battery_low(void) { return false; }
bool muse_state_sleep(void) { return false; }
bool muse_state_wake(void) { return false; }
bool muse_state_have_reply(void) { return false; }
bool muse_state_have_data(void) { return false; }
bool muse_state_have_note(void) { return false; }
bool muse_state_have_icon(void) { return false; }
bool muse_state_reply_volume(void) { return false; }
bool muse_state_reply_done(void) { return false; }
bool muse_state_reply_closed(void) { return false; }
bool muse_state_reply_at(void) { return false; }
bool muse_state_reply_fade(void) { return false; }
bool muse_state_reply_fail(void) { return false; }
bool muse_state_reply_hint(void) { return false; }
bool muse_state_reply_caption(void) { return false; }
bool muse_state_reply_state(void) { return false; }
bool muse_state_reply_level(void) { return false; }
bool muse_state_reply_progress(void) { return false; }
bool muse_state_reply_mode(void) { return false; }
void muse_state_set_reply_volume(int v) { (void)v; }
void muse_state_set_reply_done(bool b) { (void)b; }
void muse_state_set_reply_closed(bool b) { (void)b; }
void muse_state_set_reply_at(int64_t t) { (void)t; }
void muse_state_set_reply_fade(int v) { (void)v; }
void muse_state_set_reply_fail(bool b) { (void)b; }
void muse_state_set_reply_hint(const char *s) { (void)s; }
void muse_state_set_reply_caption(const char *s) { (void)s; }
void muse_state_set_reply_state(int v) { (void)v; }
void muse_state_set_reply_level(float l) { (void)l; }
void muse_state_set_reply_progress(float p) { (void)p; }
void muse_state_set_reply_mode(int v) { (void)v; }
bool muse_settings_mute_mic(void) { return false; }
bool muse_settings_voice_notes(void) { return false; }
bool muse_settings_hands_free(void) { return false; }
bool muse_settings_ble_audio(void) { return false; }
bool muse_settings_ble_live_call(void) { return false; }
void muse_settings_set_tone(int v) { (void)v; }
void muse_settings_set_vol(int v) { (void)v; }
void muse_settings_set_bright(int v) { (void)v; }
void muse_settings_set_bright_auto(bool b) { (void)b; }
void muse_settings_set_sleep(int v) { (void)v; }
void muse_settings_set_face(int v) { (void)v; }
void muse_settings_set_listen(int v) { (void)v; }
void muse_settings_set_wake(bool b) { (void)b; }
void muse_settings_set_mute(bool b) { (void)b; }
void muse_settings_set_face_down(int v) { (void)v; }
void muse_settings_set_tap(int v) { (void)v; }
void muse_settings_set_volume(int v) { (void)v; }
void muse_settings_set_volume_pct(int v) { (void)v; }
void muse_settings_set_vol_show(int v) { (void)v; }
void muse_settings_set_muted(bool b) { (void)b; }
void muse_settings_set_voice_notes(bool b) { (void)b; }
void muse_settings_set_hands_free(bool b) { (void)b; }
void muse_settings_set_ble_audio(bool b) { (void)b; }
void muse_settings_set_ble_live_call(bool b) { (void)b; }
void muse_settings_set_wifi(const char *ssid, const char *pass) { (void)ssid; (void)pass; }
void muse_settings_set_quiet(bool b) { (void)b; }
void muse_settings_set_sleep_off(bool b) { (void)b; }
void muse_settings_set_mute_off(bool b) { (void)b; }
void muse_settings_set_motion(bool b) { (void)b; }
void muse_settings_set_turn(int v) { (void)v; }
void muse_settings_set_turn_dot(int v) { (void)v; }
void muse_settings_set_sleep_off_at(int64_t t) { (void)t; }
void muse_settings_set_mute_off_at(int64_t t) { (void)t; }
void muse_settings_set_quiet_at(int64_t t) { (void)t; }

int main(int argc, char **argv)
{
    assert(argc == 2);
    s_scenario = atoi(argv[1]);
    if (s_scenario == 5) s_aec_should_start = false;
    if (s_scenario == 3) s_max_frames = 310;
    if (s_scenario == 4) s_max_frames = 170;
    if (s_scenario == 1) s_max_frames = 250;
    if (s_scenario == 2) s_max_frames = 180;
    if (s_scenario == 7) s_max_frames = 150;
    if (s_scenario == 8) s_max_frames = 280;

    /* Run hands-free (or PTT in scenario 6). */
    run_call(s_scenario == 6, 0);

    if (s_scenario == 1) {
        assert(full_duplex_lines == 1 && half_duplex_lines == 0);
        assert(s_aec_start_calls == 1 && s_aec_stop_calls == 1);
        assert(s_barge_calls == 0);
        assert(s_mic_feed_mismatch == 0);
        assert(s_send_zero_audible > 150 && s_send_nonzero_audible == 0);
        assert(aec_reply_lines == 1);
        assert(strstr(aec_reply_logs[0], "barge=no") != NULL);
        assert(strstr(aec_reply_logs[0], "passed=0") != NULL);
        assert(strstr(aec_reply_logs[0], "clean=-66.") != NULL);
    } else if (s_scenario == 2) {
        assert(full_duplex_lines == 1 && half_duplex_lines == 0);
        assert(s_barge_calls == 0);
        assert(aec_reply_lines == 1);
        assert(strstr(aec_reply_logs[0], "barge=no") != NULL);
    } else if (s_scenario == 3) {
        assert(full_duplex_lines == 1 && half_duplex_lines == 0);
        assert(s_barge_calls == 2);
        assert(s_barge_frames[0] >= 82 && s_barge_frames[0] <= 88);
        assert(s_barge_frames[1] >= 217 && s_barge_frames[1] <= 225);
        assert(s_send_nonzero_audible > 0);  /* soft -62 dBFS passed through after barge! */
        assert(aec_reply_lines == 2);
        assert(strstr(aec_reply_logs[0], "barge=yes+") != NULL);
        assert(strstr(aec_reply_logs[1], "barge=yes+") != NULL);
        assert(strcmp(s_caption_after_barge, "In a call, press to hang up") == 0);
        assert(s_view_hist[s_barge_frames[0] + 1] == MUSE_VOICE_VIEW_LISTENING);
    } else if (s_scenario == 4) {
        assert(s_barge_calls == 2);
        assert(aec_reply_lines == 2);
        assert(strstr(aec_reply_logs[0], "barge=yes+") != NULL);
        assert(strstr(aec_reply_logs[1], "barge=yes+") != NULL);
    } else if (s_scenario == 5) {
        assert(half_duplex_lines == 1 && full_duplex_lines == 0);
        assert(s_aec_start_calls == 1 && s_aec_stop_calls == 0 && s_aec_feed_calls == 0);
        assert(s_barge_calls == 0);
        assert(!s_mic_sent_while_audible);
        assert(aec_reply_lines == 0);
    } else if (s_scenario == 6) {
        assert(half_duplex_lines == 1 && full_duplex_lines == 0);
        assert(s_aec_start_calls == 0 && s_aec_feed_calls == 0);
        assert(s_barge_calls == 0);
    } else if (s_scenario == 7) {
        assert(full_duplex_lines == 1);
        assert(s_barge_calls == 0);
        assert(aec_reply_lines == 0);
    } else if (s_scenario == 8) {
        assert(full_duplex_lines == 1 && half_duplex_lines == 0);
        assert(s_barge_calls == 0);
        assert(s_mic_feed_mismatch == 0);
        assert(aec_reply_lines == 1);
        assert(strstr(aec_reply_logs[0], "barge=no") != NULL);
    }
    return 0;
}
'''


class BargeInLocalTrigger(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        stage = Path(cls.tmp.name)
        for source in MUSE.glob('*.h'):
            shutil.copyfile(source, stage / source.name)
        shutil.copyfile(MUSE / 'muse_voice.c', stage / 'muse_voice.c')
        shutil.copyfile(ROOT / 'tests/muse_ptt_ui_fakes.h', stage / 'muse_ptt_ui_fakes.h')
        for name in FAKE_HEADERS:
            path = stage / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "muse_ptt_ui_fakes.h"\n')
        (stage / 'sdkconfig.h').write_text(
            '#pragma once\n'
            '#define CONFIG_MUSE_REALTIME_VOICE 1\n'
            '#define CONFIG_MUSE_VOICE_SOFTWARE_AEC 1\n'
            '#define CONFIG_MUSE_VOICE_AEC_REF_DELAY_CHUNKS 2\n'
            '#define CONFIG_MUSE_VOICE_SESSION 1\n'
            '#define CONFIG_SPIRAM 1\n'
            '#define CONFIG_MUSE_DEFAULT_VOLUME 20\n'
        )
        src = stage / 'harness.c'
        src.write_text(HARNESS_C)
        cls.binary = stage / 'harness'
        cmd = [*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11',
               '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
               '-Wno-unused-variable', '-Wno-unused-function',
               '-ffunction-sections', '-fdata-sections', *LINK_GC,
               '-g', '-O1', *sanitizer_flags(), *NO_PIE,
               '-include', str(ROOT / 'tests/host_compat.h'),
               '-I', str(stage),
               '-I', str(MG / 'include'),
               str(src),
               str(MUSE / 'muse_voice_call_core.c'),
               str(MUSE / 'muse_mic_ring.c'),
               str(MUSE / 'muse_turn_dot.c'),
               '-lm', '-o', str(cls.binary)]
        subprocess.run(cmd, check=True)

    def test_echo_only_does_not_trigger_and_silences_clean_residual(self):
        subprocess.run([str(self.binary), '1'], check=True)

    def test_learning_window_does_not_trigger(self):
        subprocess.run([str(self.binary), '2'], check=True)

    def test_talker_triggers_once_per_reply_passes_soft_clean_and_rearms(self):
        subprocess.run([str(self.binary), '3'], check=True)

    def test_reply_start_rearms_latch_during_tail(self):
        subprocess.run([str(self.binary), '4'], check=True)

    def test_aec_start_failure_falls_back_to_half_duplex(self):
        subprocess.run([str(self.binary), '5'], check=True)

    def test_ptt_mode_unchanged(self):
        subprocess.run([str(self.binary), '6'], check=True)

    def test_muted_speaker_does_not_trigger(self):
        subprocess.run([str(self.binary), '7'], check=True)

    def test_steady_fan_wind_noise_over_playback_does_not_barge(self):
        subprocess.run([str(self.binary), '8'], check=True)


if __name__ == '__main__':
    unittest.main()
