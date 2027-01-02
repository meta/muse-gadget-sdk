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

/* The real main/camera_upload.c against a fake session: the multipart body it sends, the path it reports, and every
 * way an upload can fail. Time moves only in vTaskDelay() and a refused send. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "camera_upload.h"
#include "noise_control.h"

#define SESSION 77
#define LARGEST_PIECE 4059   /* what a BLE session's smallest message (4096 bytes) has room for */

static int64_t s_now;
static struct timeval s_clock;
static uint32_t s_draws;     /* of random numbers, for this upload */
static char s_type[80];
static char s_body[20000];
static size_t s_body_len;
static bool s_ended, s_refuse_open, s_refuse_send, s_cancelled;
static int s_opens, s_answer_status;     /* the answer once the body ended; 0: none comes */
static const char *s_answer;
static noise_ctrl_req_cb s_cb;
static void *s_ctx;

int64_t esp_timer_get_time(void) { return s_now; }
const char *identity_ble_name(void) { return "Muse Gadget/A1\r\n"; }
int fake_gettimeofday(struct timeval *tv, void *tz) { (void)tz; *tv = s_clock; return 0; }
/* The name's is a0, then each boundary's two are the same (a1 a1, a2 a2, ...): which of them is drawn first is up to the
 * compiler. */
uint32_t esp_random(void) { return 0xa0 + (s_draws++ + 1) / 2; }

void vTaskDelay(int ms)
{
    s_now += ms * 1000LL;
    if (s_ended && s_answer_status && s_cb) {
        noise_ctrl_req_cb cb = s_cb;
        s_cb = NULL;
        if (s_answer_status < 0) {
            cb(s_ctx, s_answer_status, NULL, 0, false);
        } else {   /* the head, then the body in a chunk of its own */
            cb(s_ctx, s_answer_status, NULL, 0, false);
            cb(s_ctx, 0, (const uint8_t *)s_answer, strlen(s_answer), true);
        }
    }
}

int64_t noise_ctrl_req_open_bound_hdr(uint32_t session, bool gadget_api, const char *verb, const char *path,
                                      const char *const *headers, bool end_body, noise_ctrl_req_cb cb,
                                      noise_ctrl_req_hdr_cb hdr_cb, void *ctx)
{
    assert(session == SESSION && !gadget_api && !end_body && !hdr_cb);
    assert(!strcmp(verb, "POST") && !strcmp(path, "/fs/upload") && !strcmp(headers[0], "Content-Type"));
    snprintf(s_type, sizeof(s_type), "%s", headers[1]);   /* the headers are only good during the call */
    s_opens++;
    s_cb = cb;
    s_ctx = ctx;
    return s_refuse_open ? 0 : 9;
}

bool noise_ctrl_req_send(int64_t id, const void *data, size_t len, bool end, int wait_ms)
{
    assert(id == 9 && len && len <= LARGEST_PIECE && !s_ended && wait_ms > 0);
    if (s_refuse_send) {
        s_now += wait_ms * 1000LL;
        return false;
    }
    assert(s_body_len + len < sizeof(s_body));
    memcpy(s_body + s_body_len, data, len);
    s_body_len += len;
    s_ended = end;
    return true;
}

void noise_ctrl_req_cancel(int64_t id) { assert(id == 9); s_cancelled = true; }

static void fresh(int status, const char *answer)
{
    s_body_len = 0;
    s_ended = s_refuse_open = s_refuse_send = s_cancelled = false;
    s_opens = 0;
    s_draws = 0;
    s_answer_status = status;
    s_answer = answer;
    s_clock = (struct timeval){1798709212, 45678};   /* 2026-12-31 09:26:52.045 UTC */
}

static char *encoded(const uint8_t *d, size_t n)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = malloc((n + 2) / 3 * 4 + 1), *p = out;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        *p++ = T[v >> 18];
        *p++ = T[v >> 12 & 63];
        *p++ = i + 1 < n ? T[v >> 6 & 63] : '=';
        *p++ = i + 2 < n ? T[v & 63] : '=';
    }
    *p = '\0';
    return out;
}

static void failed(const char *b64, const char *why)
{
    camera_upload_t r;
    int64_t t0 = s_now;
    assert(!camera_upload(SESSION, b64, &r) && !strcmp(r.error, why));
    assert(s_now - t0 <= (CAMERA_UPLOAD_MS + 100) * 1000LL);
}

int main(void)
{
    /* SOI, an APP0 of 4 bytes, SOF0 for 640x480, then enough to need more than one piece. */
    static uint8_t jpeg[9001] = {0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 1, 2, 0xFF, 0xC0, 0, 17, 8, 1, 0xE0, 2, 0x80};
    for (size_t i = 17; i < sizeof(jpeg); i++) {
        jpeg[i] = (uint8_t)(i * 31);
    }
    char *b64 = encoded(jpeg, sizeof(jpeg));
    camera_upload_t r;

    /* Saved: the body carries the path and the exact JPEG; the name can't break out of its field or folder. */
    fresh(200, "{\"ok\":true}");
    assert(camera_upload(SESSION, b64, &r) && !r.error && !s_cancelled);
#define NAME "workspace/devices/camera/Muse-Gadget-A1---20261231-092652-045Z-"
    assert(!strcmp(r.path, NAME "1-000000a0.jpg"));
    assert(!strcmp(s_type, "multipart/form-data; boundary=muse-photo-000000a1000000a1"));
    assert(r.width == 640 && r.height == 480 && r.bytes == sizeof(jpeg));
    s_body[s_body_len] = '\0';
    assert(strstr(s_body, "name=\"path\"\r\n\r\n" NAME "1-000000a0.jpg\r\n--"));
    assert(strstr(s_body, "name=\"overwrite\"\r\n\r\nfalse\r\n--"));
    char *file = strstr(s_body, "Content-Type: image/jpeg\r\n\r\n") + 28;
    assert(!memcmp(file, jpeg, sizeof(jpeg)));
    assert(!strcmp(file + sizeof(jpeg), "\r\n--muse-photo-000000a1000000a1--\r\n") && s_ended);

    /* Another in the same millisecond has a name of its own, and a boundary the photo has in it is drawn again: here
     * the first two, one of them the photo's last bytes. */
    static const char taken[] = "--muse-photo-000000a1000000a1 muse-photo-muse-photo-000000a2000000a2";
    uint8_t *with = malloc(sizeof(jpeg));
    memcpy(with, jpeg, sizeof(jpeg));
    memcpy(with + sizeof(jpeg) - strlen(taken), taken, strlen(taken));
    char *with64 = encoded(with, sizeof(jpeg));
    fresh(200, "{}");
    assert(camera_upload(SESSION, with64, &r) && !strcmp(r.path, NAME "2-000000a0.jpg"));
    assert(!strcmp(s_type, "multipart/form-data; boundary=muse-photo-000000a3000000a3"));
    free(with64);
    free(with);

    /* Muse's answer names the file: that's the path reported. No clock yet: the time since boot. */
    fresh(201, "{\"path\":\"workspace/elsewhere.jpg\"}");
    assert(camera_upload(SESSION, b64, &r) && !strcmp(r.path, "workspace/elsewhere.jpg"));
    fresh(200, "not json");
    s_clock.tv_sec = 5;
    assert(camera_upload(SESSION, b64, &r) && strstr(r.path, "-boot") && strstr(r.path, "-4-000000a0.jpg"));

    /* Every failure says why, within the time it has. */
    fresh(403, "{\"error\":\"no\"}");
    failed(b64, "HTTP 403");
    fresh(403, "");
    camera_upload(SESSION, b64, &r);   /* the size is known all the same */
    assert(r.error && r.width == 640 && r.height == 480 && r.bytes == sizeof(jpeg));
    fresh(-1, "");
    failed(b64, "the session ended or the VM reset the upload");
    fresh(0, "");
    s_refuse_open = true;
    failed(b64, "no device session");
    fresh(0, "");
    s_refuse_send = true;
    failed(b64, "the connection to Muse is busy");
    assert(s_cancelled);
    fresh(0, "");
    failed("not base64!", "the camera's photo couldn't be read");
    assert(!s_opens);

    /* No answer: cancelled, and one that comes later isn't taken for the next photo's. */
    fresh(0, "");
    failed(b64, "no answer in time");
    assert(s_cancelled);
    noise_ctrl_req_cb late = s_cb;
    void *late_ctx = s_ctx;
    late(late_ctx, 200, (const uint8_t *)"{}", 2, true);
    fresh(500, "");
    failed(b64, "HTTP 500");

    free(b64);
    puts("ok");
    return 0;
}
