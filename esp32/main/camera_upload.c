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

#include "camera_upload.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#include "identity.h"
#include "noise_control.h"

static const char *const TAG = "camera_upload";

#define UPLOAD_DIR "workspace/devices/camera/"
#define BOUNDARY_CAP 32
#define PIECE_BYTES 4032     /* of a body: with its framing, under the smallest session's message (4 KB, BLE) */
#define SEND_WAIT_MS 5000    /* for room in the session's queue */
#define POLL_MS 20
#define REPLY_CAP 384
#define CLOCK_SET 1700000000 /* earlier than this, the clock hasn't been set */

/* The reply, written on the session's task. A callback that comes after its upload gave up has an older generation
 * and is dropped, so it needs nothing of that upload's to still be there. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint32_t gen;
    int status;
    bool done, complete;
    size_t len;
    char body[REPLY_CAP];
} s_reply;

static void on_reply(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    portENTER_CRITICAL(&s_mux);
    if ((uint32_t)(uintptr_t)ctx == s_reply.gen && !s_reply.done) {
        if (status) {
            s_reply.status = status;
        }
        size_t room = sizeof(s_reply.body) - 1 - s_reply.len;
        size_t n = len < room ? len : room;
        if (n) {
            memcpy(s_reply.body + s_reply.len, data, n);
            s_reply.len += n;
        }
        s_reply.complete = end && status >= 0;
        s_reply.done = end || status < 0;
    }
    portEXIT_CRITICAL(&s_mux);
}

static bool reply_done(void)
{
    portENTER_CRITICAL(&s_mux);
    bool done = s_reply.done;
    portEXIT_CRITICAL(&s_mux);
    return done;
}

/* The frame size, from the JPEG's start-of-frame marker. */
static void jpeg_size(const uint8_t *j, size_t n, int *w, int *h)
{
    *w = *h = 0;
    for (size_t i = 2; i + 9 <= n && j[i] == 0xFF;) {
        uint8_t m = j[i + 1];
        if (m == 0xFF) {
            i++;   /* a fill byte */
            continue;
        }
        if (m >= 0xC0 && m <= 0xC2) {
            *h = j[i + 5] << 8 | j[i + 6];
            *w = j[i + 7] << 8 | j[i + 8];
            return;
        }
        i += 2 + (size_t)(j[i + 2] << 8 | j[i + 3]);
    }
}

/* workspace/devices/camera/<gadget>-<UTC to the ms>Z-<count>-<random>.jpg, or -boot<ms>- before the clock is set. The
 * count tells apart photos of one boot, the random part those of different ones. */
static void photo_path(char *out, size_t cap)
{
    static unsigned count;
    char when[32];
    struct timeval now = {0};
    struct tm utc;
    gettimeofday(&now, NULL);
    if (now.tv_sec >= CLOCK_SET && gmtime_r(&now.tv_sec, &utc)) {
        size_t n = strftime(when, sizeof(when), "%Y%m%d-%H%M%S", &utc);
        snprintf(when + n, sizeof(when) - n, "-%03dZ", (int)(now.tv_usec / 1000));
    } else {
        snprintf(when, sizeof(when), "boot%lld", (long long)(esp_timer_get_time() / 1000));
    }
    snprintf(out, cap, UPLOAD_DIR "%s-%s-%u-%08" PRIx32 ".jpg", identity_ble_name(), when, ++count, esp_random());
    for (char *p = out + strlen(UPLOAD_DIR); *p; p++) {
        bool plain = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9');
        if (!plain && *p != '-' && *p != '.') {
            *p = '-';   /* nothing that ends a multipart field or leaves the folder */
        }
    }
}

static bool send_all(int64_t id, const uint8_t *data, size_t len, bool end, int64_t deadline_us)
{
    for (size_t off = 0; off < len && !reply_done();) {
        int64_t left_ms = (deadline_us - esp_timer_get_time()) / 1000;
        size_t n = len - off < PIECE_BYTES ? len - off : PIECE_BYTES;
        if (left_ms <= 0 || !noise_ctrl_req_send(id, data + off, n, end && off + n == len,
                                                 left_ms < SEND_WAIT_MS ? (int)left_ms : SEND_WAIT_MS)) {
            return false;
        }
        off += n;
    }
    return true;
}

/* Sends the photo and waits for the answer: NULL once it's saved, or why not. */
static const char *post(uint32_t session, const uint8_t *jpeg, size_t len, camera_upload_t *out)
{
    char boundary[BOUNDARY_CAP], type[BOUNDARY_CAP + 32], head[640], tail[BOUNDARY_CAP + 8];
    do {   /* one that isn't in the photo, which would end there */
        snprintf(boundary, sizeof(boundary), "muse-photo-%08" PRIx32 "%08" PRIx32, esp_random(), esp_random());
    } while (memmem(jpeg, len, boundary, strlen(boundary)));
    snprintf(type, sizeof(type), "multipart/form-data; boundary=%s", boundary);
    int tail_len = snprintf(tail, sizeof(tail), "\r\n--%s--\r\n", boundary);
    int head_len = snprintf(head, sizeof(head),
                            "--%s\r\nContent-Disposition: form-data; name=\"path\"\r\n\r\n%s\r\n"
                            "--%s\r\nContent-Disposition: form-data; name=\"overwrite\"\r\n\r\nfalse\r\n"
                            "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
                            "Content-Type: image/jpeg\r\n\r\n",
                            boundary, out->path, boundary, boundary, out->path + strlen(UPLOAD_DIR));
    if (head_len <= 0 || head_len >= (int)sizeof(head)) {
        return "the photo's name is too long";
    }
    const char *const headers[] = {"Content-Type", type, "Accept", "application/json", NULL};
    int64_t deadline_us = esp_timer_get_time() + CAMERA_UPLOAD_MS * 1000LL;

    portENTER_CRITICAL(&s_mux);
    uint32_t gen = ++s_reply.gen;
    s_reply.status = 0;
    s_reply.done = s_reply.complete = false;
    s_reply.len = 0;
    portEXIT_CRITICAL(&s_mux);

    int64_t id = noise_ctrl_req_open_bound_hdr(session, false, "POST", "/fs/upload", headers, false, on_reply, NULL,
                                               (void *)(uintptr_t)gen);
    if (!id) {
        return "no device session";
    }
    bool sent = send_all(id, (const uint8_t *)head, (size_t)head_len, false, deadline_us)
                && send_all(id, jpeg, len, false, deadline_us)
                && send_all(id, (const uint8_t *)tail, (size_t)tail_len, true, deadline_us);
    while (sent && !reply_done() && esp_timer_get_time() < deadline_us) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }

    char body[REPLY_CAP];
    portENTER_CRITICAL(&s_mux);
    s_reply.gen++;   /* nothing more is wanted of this one */
    int status = s_reply.status;
    bool done = s_reply.done, complete = s_reply.complete;
    memcpy(body, s_reply.body, s_reply.len);
    body[s_reply.len] = '\0';
    portEXIT_CRITICAL(&s_mux);
    if (!done) {
        noise_ctrl_req_cancel(id);
        return sent ? "no answer in time" : "the connection to Muse is busy";
    }
    if (!complete) {
        return "the session ended or the VM reset the upload";
    }
    if (status < 200 || status >= 300) {
        snprintf(out->http, sizeof(out->http), "HTTP %d", status);
        return out->http;
    }
    /* Muse's answer names the file it wrote, if that isn't the one asked for. */
    cJSON *reply = cJSON_ParseWithLength(body, strlen(body));
    const cJSON *path = cJSON_GetObjectItem(reply, "path");
    if (cJSON_IsString(path) && path->valuestring[0] && strlen(path->valuestring) < sizeof(out->path)) {
        strcpy(out->path, path->valuestring);
    }
    cJSON_Delete(reply);
    return NULL;
}

bool camera_upload(uint32_t session, const char *jpeg_base64, camera_upload_t *out)
{
    memset(out, 0, sizeof(*out));
    int64_t t0 = esp_timer_get_time();
    size_t in = strlen(jpeg_base64), cap = in / 4 * 3 + 3;
    uint8_t *jpeg = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jpeg) {
        out->error = "no memory for the upload";
    } else if (mbedtls_base64_decode(jpeg, cap, &out->bytes, (const unsigned char *)jpeg_base64, in) != 0) {
        out->error = "the camera's photo couldn't be read";
    } else {
        jpeg_size(jpeg, out->bytes, &out->width, &out->height);
        photo_path(out->path, sizeof(out->path));
        out->error = post(session, jpeg, out->bytes, out);
    }
    heap_caps_free(jpeg);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    if (out->error) {
        ESP_LOGW(TAG, "photo not saved (%s) after %d ms", out->error, ms);
    } else {
        ESP_LOGI(TAG, "photo saved as %s: %u bytes in %d ms", out->path, (unsigned)out->bytes, ms);
    }
    return !out->error;
}
