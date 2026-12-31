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

"""Run the production reply loop with audio gaps, resumption and interruption."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ReplyAudioGap(unittest.TestCase):
    def test_reply_loop(self):
        source = (ROOT / 'components/muse/muse_voice.c').read_text()
        start = source.index('static bool chat_reply(')
        reply = source[start:source.index('\n}\n', start) + 3]   # chat_reply() alone
        ui = (ROOT / 'components/muse/muse_ui.c').read_text()
        pose = ui[ui.index('    muse_pose_t pose = {'):]
        pose_mode = pose.split('.mode = ', 1)[1].split(',\n', 1)[0]
        code = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "muse_chat.h"
#include "muse_state.h"
#undef strlcpy
#define strlcpy test_strlcpy
#define MUSE_AUDIO_CHUNK 320
#define MUSE_AUDIO_RATE 16000
#define MUSE_PTT_DOWN 1
#define REPLY_AUDIO_GAP_US 200000
#define REPLY_COMPLETE_HOLD_MS 300
#define REPLY_COMPLETE_POLL_MS 10
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
static atomic_bool s_reply_waiting;
static bool s_fail_caption, s_fail_away;
static bool muse_voice_reply_waiting(void) { return atomic_load(&s_reply_waiting); }
static int step, scenario, captions, silence_writes;
static muse_reader_t reader;
void muse_state_set_reader(muse_reader_t r) { reader=r; }
bool muse_chat_has_tts(void) { return false; }
uint32_t muse_chat_reader_key(int message) { return message==0 && scenario!=3 ? 42 : 0; }
/* The text's own share, apart from the ring's: the first message's text has had its time. */
float muse_chat_reader_shown(size_t played,int message) { (void)played; return message==0 ? 1 : .25f; }
static bool sent;
static bool emptied;          /* scenario 3: the reply taken back while it's being said */
static char last_caption[64];
static int64_t now;
static float progress;
static muse_mode_t mode;
static void muse_wakeword_set_playback(bool active) { (void)active; }
void muse_state_poke(void) {}
void muse_state_set_progress(float p) { progress=p; }
void muse_state_set_mode(muse_mode_t m) { mode=m; }
void muse_state_set_level(float f) { (void)f; }
void muse_state_set_caption(const char *fmt, ...) {
    va_list args; va_start(args, fmt); vsnprintf(last_caption, sizeof(last_caption), fmt, args); va_end(args);
    captions++;
}
static int64_t esp_timer_get_time(void) { return now; }
static void vTaskDelay(int ms) { now += ms * 1000; }
static size_t strlcpy(char *dst,const char *src,size_t n) {
    snprintf(dst,n,"%s",src); return strlen(src);
}
static void go_idle(const char *text) { (void)text; mode=MUSE_MODE_IDLE; progress=0; }
static bool got_event(int event) {
    (void)event;
    return (scenario==1 && step==3) || (scenario==5 && step==0);
}
void muse_chat_turn_cancel(void) {}
muse_chat_ev_t muse_chat_turn_event(char *text,size_t cap) {
    (void)cap; text[0]=0;
    if (!sent) { sent=true; return MUSE_CHAT_EV_SENT; }
#if !CONFIG_MUSE_VOICE_SESSION
    if (step==1) { step++; strcpy(text,"heard"); return MUSE_CHAT_EV_HEARD; }
    if (step==3) { step++; strcpy(text,"reply"); return MUSE_CHAT_EV_REPLY; }
    if (step==5) { assert(!strcmp(last_caption,"reply")); step++; emptied=true; return MUSE_CHAT_EV_REPLY; }
    if (step==7) { step++; return MUSE_CHAT_EV_DONE; }
    return MUSE_CHAT_EV_NONE;
#endif
    /* Text arrives before the first frame, or a press cancels the wait. */
    if (scenario==4 && step==0) {
        assert(reader.waiting);
        step++;
        strcpy(text,"reply");
        return MUSE_CHAT_EV_REPLY;
    }
    if (scenario==4 && step==2) { step++; return MUSE_CHAT_EV_DONE; }
    if (step==3 && scenario==2) return MUSE_CHAT_EV_ERROR;
    if (step==2 && scenario==3 && !emptied) { emptied=true; return MUSE_CHAT_EV_REPLY; }
    if (step==5) { step++; return MUSE_CHAT_EV_DONE; }
    return MUSE_CHAT_EV_NONE;
}
size_t muse_chat_turn_read(int16_t *buf,size_t frames,int wait_ms) {
    (void)wait_ms;
#if !CONFIG_MUSE_VOICE_SESSION
    if (step==0 || step==2) assert(reader.waiting && !reader.text_only);
    if (step==4) assert(!reader.waiting && reader.text_only);
    if (step==6) assert(!reader.waiting && !reader.text_only && !last_caption[0]);
    assert(step<=8);
    step++;
    return 0;
#endif
    if (scenario==4) {
        /* Streamed text keeps the wait until a message plays: no caption layout in between. */
        assert(reader.waiting && !reader.key && step<4);
        step++;
        return 0;
    }
    assert(step<7);
    if (step==0) assert(reader.waiting);
    if (step==1) assert(!reader.waiting && reader.text_only==(scenario!=3) && reader.progress==1 && reader.shown==1);
    /* Identical zero samples, but the second message has speech. */
    if (step==4) assert(!reader.waiting && !reader.text_only && reader.progress==.2f && reader.shown==.25f);
    if (step==1) {
        assert(mode==MUSE_MODE_SPEAKING && !atomic_load(&s_reply_waiting));
        now+=100000; /* a brief underflow must not flicker the avatar */
    } else if (step==2) {
        assert(!atomic_load(&s_reply_waiting));
        now+=200000;
    } else if (step==3) {
        assert(atomic_load(&s_reply_waiting));
        assert(mode==MUSE_MODE_SPEAKING && progress==.99f);
    } else if (step==4) {
        assert(!atomic_load(&s_reply_waiting)); /* new audio resumes animation */
        assert(progress==.99f); /* still forward-only across messages */
    }
    int current=step++;
    if (current==0 || current==3) {
        memset(buf,0,frames*sizeof(*buf)); /* even quiet PCM is buffered audio */
        return frames;
    }
    return 0;
}
static float muse_audio_level(const int16_t *buf,size_t n) { (void)buf; (void)n; return 0; }
static void muse_audio_write_end(void) {}   /* the speech chain's tail */
static void muse_audio_write(const int16_t *buf,size_t n) {
    (void)buf; (void)n;
    if (step==1) assert(reader.text_only==(scenario!=3));
    if (step==4) assert(!reader.text_only);
    if (step!=1 && step!=4) silence_writes++;
    now+=20000;
}
float muse_turn_progress(size_t played,int *message) {
    *message=played>320 ? 1 : 0;
    return played>320 ? .2f : 1;
}
bool muse_chat_turn_caption(size_t played,char *page,size_t cap) {
    (void)played;
    if (emptied) return false;   /* nothing left to show */
    snprintf(page,cap,"reply"); return true;
}
''' + reply + '\nstatic muse_mode_t pose_mode(muse_mode_t mode) { return ' + pose_mode + '; }\n' + r'''
int main(void) {
    atomic_store(&s_reply_waiting,true);
    assert(pose_mode(MUSE_MODE_SPEAKING)==MUSE_MODE_IDLE);
    assert(pose_mode(MUSE_MODE_LISTENING)==MUSE_MODE_LISTENING);
    assert(pose_mode(MUSE_MODE_THINKING)==MUSE_MODE_THINKING);
    atomic_store(&s_reply_waiting,false);
    assert(pose_mode(MUSE_MODE_SPEAKING)==MUSE_MODE_SPEAKING);
#if !CONFIG_MUSE_VOICE_SESSION
    bool ok=false;
    assert(!chat_reply(&ok,"SENDING VOICE NOTE",true));
    assert(ok && step==9);
    return 0;
#endif
    for (scenario=0;scenario<6;scenario++) {
        step=0; now=1000000; progress=0; captions=0; silence_writes=0; emptied=false;
        sent=false;
        bool delivered=false;
        bool interrupted=chat_reply(&delivered,"SENDING VOICE NOTE",true);
        assert(interrupted==(scenario==1 || scenario==5));
        if (scenario>=4) {
            assert(delivered && !reader.waiting && step==(scenario==4 ? 4 : 0));
            continue;
        }
        assert(!atomic_load(&s_reply_waiting));
        assert(silence_writes>=2 && captions>0);
        if (scenario==0 || scenario==3) assert(delivered && progress==1);
        else assert(progress==0);
        /* Taken back while being said: its page goes. */
        if (scenario==3) assert(!last_caption[0]);
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'reply.c').write_text(code)
            for session, latest in ((0, 0), (1, 0), (1, 1)):
                with self.subTest(session=session, latest=latest):
                    subprocess.run([
                        os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        f'-DCONFIG_MUSE_LATEST_REPLY={latest}', f'-DCONFIG_MUSE_VOICE_SESSION={session}',
                        '-I', str(ROOT / 'components/muse'), str(path / 'reply.c'),
                        '-o', str(path / 'reply'),
                    ], check=True)
                    subprocess.run([str(path / 'reply')], check=True)


if __name__ == '__main__':
    unittest.main()
