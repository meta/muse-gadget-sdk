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

/*
 * POST /fs/upload, the gadget's file write (muse_vm_upload.h). The request
 * carries the headers Muse's own chat requests on Link's session do
 * (components/muse/muse_chat_link.c): an x-request-id and the x-app-id. A
 * refusal's status and the first bytes of its body go to the log.
 */

#include "muse_vm_upload.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "muse_link.h"
#include "sdkconfig.h"

static const char *TAG = "muse_vm_upload";

/* The VM requires the same app identity as Muse's own chat requests on Link's session (muse_chat_link.c). */
#define APP_ID "hatch-web"
#define POLL_MS 20
#define SEND_WAIT_MS 5000
#define BODY_PIECE 4032   /* of a body: with its framing, under the smallest session's message (4 KB, BLE) */
#define ERR_BYTES 128     /* of a reply's body, for the caller and the log */
#define ANSWER_ENOUGH 1023   /* bytes of a 200 or 206 answer's body that make it an answer, its end or not */

/* ---- The gadget's folder ---- */

static char s_gadget_dir[80];
static pthread_once_t s_gadget_dir_once = PTHREAD_ONCE_INIT;

static void init_gadget_dir(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_gadget_dir, sizeof(s_gadget_dir), "workspace/gadgets/devices/%s%s-%02X%02X%02X",
             CONFIG_HOMEHUB_BLE_NAME_PREFIX, CONFIG_HOMEHUB_BLE_NAME_SUFFIX, mac[3], mac[4], mac[5]);
}

const char *muse_vm_gadget_dir(void)
{
    pthread_once(&s_gadget_dir_once, init_gadget_dir);
    return s_gadget_dir;
}

/* ---- POST /fs/upload: a file written whole (plain C, tested on the host) ---- */

/* The fields before the file's bytes: the path, replacing a file there, parent folders made. */
size_t muse_vm_upload_head(char *out, size_t cap, const char *boundary, const char *path) {
    int n = snprintf(out, cap,
                     "--%s\r\nContent-Disposition: form-data; name=\"path\"\r\n\r\n%s\r\n"
                     "--%s\r\nContent-Disposition: form-data; name=\"overwrite\"\r\n\r\ntrue\r\n"
                     "--%s\r\nContent-Disposition: form-data; name=\"create_parent\"\r\n\r\ntrue\r\n"
                     "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"data\"\r\n"
                     "Content-Type: application/octet-stream\r\n\r\n",
                     boundary, path, boundary, boundary, boundary);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* What follows the file's bytes. */
size_t muse_vm_upload_tail(char *out, size_t cap, const char *boundary) {
    int n = snprintf(out, cap, "\r\n--%s--\r\n", boundary);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* ---- end of the host-tested part ---- */

void muse_vm_upload_type(char *content_type, size_t cap, char *boundary, size_t boundary_cap) {
    snprintf(boundary, boundary_cap, "muse-vm-%08" PRIx32 "%08" PRIx32, esp_random(), esp_random());
    snprintf(content_type, cap, "multipart/form-data; boundary=%s", boundary);
}

/* ---- The request ---- */

/* The answer to the one upload in flight, written on the session task. Frames of an earlier upload (cancelled, or
 * timed out) carry an older generation and are dropped. */
static struct {
    SemaphoreHandle_t lock;
    uint32_t gen;
    int status;
    bool done, complete, ended;   /* ended: the stream's own end came */
    char body[ERR_BYTES];   /* the start of the answer's body */
    size_t body_len, total;
} s_up;

static SemaphoreHandle_t s_one;   /* one upload at a time */
static portMUX_TYPE s_setup_mux = portMUX_INITIALIZER_UNLOCKED;

/* The locks, made by the first caller and published once, under a lock; a loser's are deleted. */
static bool setup(void)
{
    taskENTER_CRITICAL(&s_setup_mux);
    bool ready = s_one && s_up.lock;
    taskEXIT_CRITICAL(&s_setup_mux);
    if (ready) return true;
    SemaphoreHandle_t one = xSemaphoreCreateMutex(), lock = xSemaphoreCreateMutex();
    taskENTER_CRITICAL(&s_setup_mux);
    if (!s_one && one && lock) {
        s_up.lock = lock;
        s_one = one;
        one = lock = NULL;
    }
    ready = s_one && s_up.lock;
    taskEXIT_CRITICAL(&s_setup_mux);
    if (one) vSemaphoreDelete(one);
    if (lock) vSemaphoreDelete(lock);
    return ready;
}

static void on_frame(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    xSemaphoreTake(s_up.lock, portMAX_DELAY);
    if ((uint32_t)(uintptr_t)ctx == s_up.gen && !s_up.done) {
        if (status) s_up.status = status;
        size_t n = sizeof(s_up.body) - 1 - s_up.body_len;
        n = len < n ? len : n;
        if (n) memcpy(s_up.body + s_up.body_len, data, n);   /* a session's end comes with no data */
        s_up.body_len += n;
        s_up.total += len;
        bool enough = (s_up.status == 200 || s_up.status == 206) && s_up.total > ANSWER_ENOUGH;   /* as apps had it */
        s_up.complete = (end || enough) && status >= 0;
        s_up.done = end || enough || status < 0;
        s_up.ended = end || status < 0;
    }
    xSemaphoreGive(s_up.lock);
}

static bool answered(void)
{
    xSemaphoreTake(s_up.lock, portMAX_DELAY);
    bool done = s_up.done;
    xSemaphoreGive(s_up.lock);
    return done;
}

/* The first bytes of a body, printable, for the caller and the log. */
static void printable(char *out, size_t cap, const char *in, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++) {
        unsigned char c = (unsigned char)in[i];
        out[k++] = c >= 0x20 && c < 0x7F ? (char)c : c == '\n' ? ' ' : '.';
    }
    if (cap) out[k] = '\0';
}

/* Sends len bytes of the body in BODY_PIECE pieces, each waited for no longer than the deadline leaves; end ends
 * the body with the last one. Stops early once an answer came (a refusal). 1 sent, 2 answered before it all went,
 * 0 a send failed, -1 the deadline passed. */
static int send_pieces(int64_t id, const uint8_t *data, size_t len, bool end, int64_t deadline_us)
{
    if (!len && !end) return 1;
    size_t off = 0;
    do {  /* an empty body that ends still goes, as its end */
        size_t k = len - off < BODY_PIECE ? len - off : BODY_PIECE;
        int64_t left_ms = (deadline_us - esp_timer_get_time()) / 1000;
        if (answered()) return 2;
        if (left_ms <= 0) return -1;
        if (!muse_link_req_send(id, data + off, k, end && off + k == len,
                                left_ms < SEND_WAIT_MS ? (int)left_ms : SEND_WAIT_MS)) {
            return esp_timer_get_time() >= deadline_us ? -1 : 0;   /* its wait used up the time left */
        }
        off += k;
    } while (off < len);
    return 1;
}

static int64_t open_on_link(void *arg, const char *verb, const char *route, const char *const *headers,
                            bool end_body, void (*cb)(void *ctx, int status, const uint8_t *data, size_t len, bool end),
                            void *ctx)
{
    (void)arg;
    return muse_link_req_open(verb, route, headers, end_body, cb, ctx);
}

int muse_vm_upload(const char *path, const uint8_t *data, size_t len, int timeout_ms, char *reply, size_t reply_cap)
{
    return muse_vm_upload_via(open_on_link, NULL, path, data, len, timeout_ms, reply, reply_cap);
}

int muse_vm_upload_via(muse_vm_open_fn open, void *open_arg, const char *path, const uint8_t *data, size_t len,
                       int timeout_ms, char *reply, size_t reply_cap)
{
    if (reply && reply_cap) reply[0] = '\0';
    if (!setup()) return MUSE_VM_UPLOAD_NO_MEMORY;
    int64_t start = esp_timer_get_time();
    int64_t deadline = start + (int64_t)timeout_ms * 1000;
    char ctype[MUSE_VM_UPLOAD_TYPE_CAP], boundary[MUSE_VM_BOUNDARY_CAP];
    char tail[MUSE_VM_BOUNDARY_CAP + 8];
    size_t head_cap = strlen(path) + MUSE_VM_UPLOAD_HEAD_EXTRA;
    char *head = malloc(head_cap);
    if (!head) return MUSE_VM_UPLOAD_NO_MEMORY;
    muse_vm_upload_type(ctype, sizeof(ctype), boundary, sizeof(boundary));
    const uint8_t *parts[] = {(const uint8_t *)head, data, (const uint8_t *)tail};
    size_t lens[] = {muse_vm_upload_head(head, head_cap, boundary, path), len,
                     muse_vm_upload_tail(tail, sizeof(tail), boundary)};
    if (xSemaphoreTake(s_one, 0) != pdTRUE) {
        free(head);
        ESP_LOGW(TAG, "%s: another upload still runs", path);
        return MUSE_VM_UPLOAD_BUSY;
    }

    char id_text[40];
    snprintf(id_text, sizeof(id_text), "muse-vm-%08" PRIx32 "%08" PRIx32, esp_random(), esp_random());
    const char *headers[] = {"x-request-id", id_text, "x-app-id", APP_ID, "Accept", "application/json",
                             "Content-Type", ctype, NULL};
    xSemaphoreTake(s_up.lock, portMAX_DELAY);
    uint32_t token = ++s_up.gen;
    s_up.status = 0;
    s_up.done = s_up.complete = s_up.ended = false;
    s_up.body_len = s_up.total = 0;
    xSemaphoreGive(s_up.lock);

    int64_t id = open(open_arg, "POST", "/fs/upload", headers, false, on_frame, (void *)(uintptr_t)token);
    bool sent = id != 0, timed_out = false, body_in = false;
    for (int i = 0; sent && !timed_out && i < 3; i++) {   /* the last part, the tail, is never empty */
        int r = send_pieces(id, parts[i], lens[i], i == 2, deadline);
        sent = r != 0;
        timed_out = r < 0;
        body_in = i == 2 && r == 1;   /* the body's end went */
    }
    while (sent && !timed_out && !answered()) {
        if (esp_timer_get_time() >= deadline) {
            timed_out = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }

    xSemaphoreTake(s_up.lock, portMAX_DELAY);
    s_up.gen++;   /* drop anything still to come */
    int status = s_up.status;
    bool complete = s_up.complete, ended = s_up.ended;
    char body[ERR_BYTES];
    printable(body, sizeof(body), s_up.body, s_up.body_len);
    xSemaphoreGive(s_up.lock);
    if (id && !ended) muse_link_req_cancel(id);   /* an answer without its end too: its stream goes now */
    xSemaphoreGive(s_one);
    free(head);

    if (!id) {
        status = MUSE_VM_UPLOAD_NOT_SENT;
    } else if (timed_out) {
        status = MUSE_VM_UPLOAD_TIMEOUT;
    } else if (!complete || status < 0) {
        status = MUSE_VM_UPLOAD_DROPPED;   /* a session's own codes (its end, a frame too large) included */
    } else if (status >= 200 && status < 300 && !body_in) {
        status = MUSE_VM_UPLOAD_DROPPED;   /* a success before the body's end: the file isn't what was sent */
    }
    if (reply && reply_cap) snprintf(reply, reply_cap, "%s", body);
    int ms = (int)((esp_timer_get_time() - start) / 1000);
    if (status >= 200 && status < 300) {
        ESP_LOGI(TAG, "%s: %u bytes in %d ms", path, (unsigned)len, ms);
    } else {
        ESP_LOGW(TAG, "%s: %s %d after %d ms%s%s", path, status > 0 ? "HTTP" : "status", status, ms,
                 body[0] ? ": " : "", body);
    }
    return status;
}
