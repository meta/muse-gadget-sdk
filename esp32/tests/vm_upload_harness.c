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

/* components/muse/muse_vm_upload.c for test_vm_upload.py, against a scripted
 * Link session: the request is POST /fs/upload with the gadget's headers and
 * the multipart body in pieces the smallest session takes; the VM's answer,
 * a refusal (its first bytes too, made printable), a session that's down, a
 * send that fails and an answer that never comes each end it as
 * muse_vm_upload.h says; a refusal or the session's end mid-body stops the
 * body; a success before the body's end isn't one; a late frame of an upload
 * that ended never touches the next; a second upload meanwhile is refused as
 * busy; a 200 that reaches 1 KB is an answer, another 2xx only at its end; a
 * caller's own opener opens it; and the gadget's folder is its BLE name's.
 * The first upload's body goes to argv[1] for the test to parse. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vm_upload_fakes.h"
#include "muse_vm_upload.h"

#define MAX_BODY (1 << 20)

static int64_t now_us;
static uint8_t body[MAX_BODY];
static size_t body_len;
static int pieces, max_piece, opens, cancels, mac_reads;
static bool ended, open_fails, send_fails;
static char route[32], verb[8], app_id[32], ctype[96], accept_type[32], req_id[48];
static muse_link_req_cb s_cb;
static void *s_ctx, *s_old_ctx;
static int answer_status = 200, answer_at_byte = -1;   /* -1: after the body's end */
static const char *answer_body = "{\"ok\":true}";
static bool never_answer, late_frame, nested, no_session;
static int nested_status = 1;

/* An answer in frames: the first where the answer comes, each next one on the uploader's next wait. */
typedef struct {
    int status;
    const uint8_t *data;   /* NULL: len bytes of 'x' */
    size_t len;
    bool end;
} frame_t;
static const frame_t *script;
static int script_n, script_at;
static uint8_t xs[2048];

static void play(void)
{
    const frame_t *f = &script[script_at++];
    s_cb(s_ctx, f->status, f->data ? f->data : xs, f->len, f->end);
}

int64_t esp_timer_get_time(void)
{
    return now_us;
}

void vTaskDelay(uint32_t ticks)
{
    now_us += (int64_t)ticks * 1000;
    if (late_frame && s_old_ctx) {
        /* The upload that timed out answers now, while this one waits: it must change nothing. */
        s_cb(s_old_ctx, 500, (const uint8_t *)"late", 4, true);
        late_frame = false;
    }
    if (script && script_at > 0 && script_at < script_n) play();
}

uint32_t esp_random(void)
{
    return 0x1234abcd;
}

esp_err_t esp_read_mac(uint8_t *mac, int type)
{
    assert(type == ESP_MAC_WIFI_STA);
    mac_reads++;
    static const uint8_t m[6] = { 0x10, 0x20, 0x30, 0xA1, 0xB2, 0xC3 };
    memcpy(mac, m, 6);
    return 0;
}

static void answer(void)
{
    if (never_answer) return;
    if (no_session) {
        s_cb(s_ctx, -3, NULL, 0, true);   /* no session came for it: its own code, no data */
        return;
    }
    if (script) {
        if (script_at == 0) play();
        return;
    }
    s_cb(s_ctx, answer_status, (const uint8_t *)answer_body, strlen(answer_body), true);
}

int64_t muse_link_req_open(const char *v, const char *path, const char *const *headers, bool end_body,
                           muse_link_req_cb cb, void *ctx)
{
    opens++;
    if (open_fails) return 0;
    assert(!end_body);
    snprintf(verb, sizeof(verb), "%s", v);
    snprintf(route, sizeof(route), "%s", path);
    for (int i = 0; headers[i]; i += 2) {
        const char *name = headers[i], *value = headers[i + 1];
        if (!strcmp(name, "x-app-id")) snprintf(app_id, sizeof(app_id), "%s", value);
        if (!strcmp(name, "Content-Type")) snprintf(ctype, sizeof(ctype), "%s", value);
        if (!strcmp(name, "Accept")) snprintf(accept_type, sizeof(accept_type), "%s", value);
        if (!strcmp(name, "x-request-id")) snprintf(req_id, sizeof(req_id), "%s", value);
    }
    s_cb = cb;
    s_ctx = ctx;
    body_len = 0;
    ended = false;
    return 42;
}

bool muse_link_req_send(int64_t id, const void *data, size_t len, bool end_body, int wait_ms)
{
    assert(id == 42 && wait_ms > 0 && wait_ms <= 5000 && !ended);
    if (send_fails) return false;
    if (nested) {
        /* Another task's upload, while this one sends: refused at once, nothing of it sent. */
        nested = false;
        char r[8];
        int before = opens;
        nested_status = muse_vm_upload("x/other", (const uint8_t *)"z", 1, 5000, r, sizeof(r));
        assert(opens == before);
    }
    assert(body_len + len <= MAX_BODY);
    memcpy(body + body_len, data, len);
    body_len += len;
    pieces++;
    if ((int)len > max_piece) max_piece = (int)len;
    if (answer_at_byte >= 0 && (int)body_len >= answer_at_byte) {
        answer();   /* a refusal before the body is all in */
        answer_at_byte = -1;
    }
    if (end_body) {
        ended = true;
        answer();
    }
    return true;
}

void muse_link_req_cancel(int64_t id)
{
    assert(id == 42);
    cancels++;
}

static int via_calls;
static int64_t open_via(void *arg, const char *v, const char *route, const char *const *headers, bool end_body,
                        void (*cb)(void *ctx, int status, const uint8_t *data, size_t len, bool end), void *ctx)
{
    assert(arg == &via_calls && !strcmp(v, "POST") && !strcmp(route, "/fs/upload"));
    via_calls++;
    return muse_link_req_open(v, route, headers, end_body, cb, ctx);
}

static void reset(void)
{
    pieces = max_piece = opens = cancels = 0;
    body_len = 0;
    open_fails = send_fails = never_answer = no_session = false;
    answer_status = 200;
    answer_at_byte = -1;
    answer_body = "{\"ok\":true}";
    script = NULL;
    script_n = script_at = 0;
}

static void play_script(const frame_t *frames, int n)
{
    script = frames;
    script_n = n;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    memset(xs, 'x', sizeof(xs));
    /* The gadget's folder: its BLE name, read once. */
    assert(!strcmp(muse_vm_gadget_dir(), "workspace/gadgets/devices/MuseGadget-A1B2C3"));
    assert(!strcmp(muse_vm_gadget_dir(), "workspace/gadgets/devices/MuseGadget-A1B2C3") && mac_reads == 1);

    /* A photo's worth, answered 200: POST /fs/upload with the gadget's headers; the body in pieces of at most
     * 4032 bytes, which the test reads back as the form. */
    size_t len = 153600;
    uint8_t *data = malloc(len);
    for (size_t i = 0; i < len; i++) data[i] = (uint8_t)(i * 13 + (i >> 9));
    char reply[64];
    int st = muse_vm_upload("workspace/gadgets/devices/MuseGadget-A1B2C3/camera/photo.jpg", data, len, 20000,
                            reply, sizeof(reply));
    assert(st == 200 && !strcmp(reply, "{\"ok\":true}") && cancels == 0);
    assert(!strcmp(verb, "POST") && !strcmp(route, "/fs/upload") && !strcmp(app_id, "hatch-web"));
    assert(!strcmp(accept_type, "application/json") && strlen(req_id) > 8);
    assert(!strncmp(ctype, "multipart/form-data; boundary=", 30));
    assert(max_piece <= 4032 && pieces > (int)(len / 4032));
    FILE *f = fopen(argv[1], "wb");
    assert(f);
    fprintf(f, "Content-Type: %s\r\n\r\n", ctype);
    fwrite(body, 1, body_len, f);
    fclose(f);

    /* A refusal: its status, and the first bytes of its body for the caller. */
    reset();
    answer_status = 403;
    answer_body = "path outside the gadget's folders";
    st = muse_vm_upload("x/y.jpg", data, 1000, 5000, reply, sizeof(reply));
    assert(st == 403 && !strcmp(reply, "path outside the gadget's folders"));

    /* One that comes mid-body stops it: no more pieces after the answer. */
    reset();
    answer_status = 413;
    answer_body = "too large";
    answer_at_byte = 10000;
    st = muse_vm_upload("x/y.jpg", data, len, 5000, reply, sizeof(reply));
    assert(st == 413 && body_len < 10000 + 4032 && !ended);
    assert(cancels == 0);   /* an answer ends the request: nothing to cancel */

    /* A refusal with control and non-ASCII bytes, in two frames and longer than the 127 bytes kept: made
     * printable, cut short, and never past the caller's buffer. */
    static uint8_t hostile[300];
    static const uint8_t lead[] = { 0x1B, '[', '2', 'J', '\r', '\n', 0x00, '\t', 0x7F, 0xC3, 0xA9, 0xFF, 'o', 'k' };
    memset(hostile, 'y', sizeof(hostile));
    memcpy(hostile, lead, sizeof(lead));
    const frame_t refusal[] = { { 400, hostile, 10, false }, { 0, hostile + 10, sizeof(hostile) - 10, true } };
    char wide[256];
    reset();
    play_script(refusal, 2);
    st = muse_vm_upload("x/y.jpg", data, 1000, 5000, wide, sizeof(wide));
    assert(st == 400 && script_at == 2 && strlen(wide) == 127 && !strncmp(wide, ".[2J. ......ok", 14));
    for (int i = 14; i < 127; i++) assert(wide[i] == 'y');
    struct {
        char reply[8];
        char guard[8];
    } narrow;
    memset(&narrow, 'G', sizeof(narrow));
    reset();
    play_script(refusal, 2);
    st = muse_vm_upload("x/y.jpg", data, 1000, 5000, narrow.reply, sizeof(narrow.reply));
    assert(st == 400 && !strcmp(narrow.reply, ".[2J. .") && !memcmp(narrow.guard, "GGGGGGGG", 8));

    /* A 200 before the body's end isn't a written file: after the head alone, or 2 KB of it mid-body (its stream
     * let go). The rest of the body never goes. */
    reset();
    answer_at_byte = 1;
    st = muse_vm_upload("x/y.jpg", data, len, 5000, reply, sizeof(reply));
    assert(st == MUSE_VM_UPLOAD_DROPPED && pieces == 1 && !ended && cancels == 0);
    const frame_t early_long[] = { { 200, NULL, 2048, false } };
    reset();
    answer_at_byte = 10000;
    play_script(early_long, 1);
    st = muse_vm_upload("x/y.jpg", data, len, 5000, reply, sizeof(reply));
    assert(st == MUSE_VM_UPLOAD_DROPPED && body_len < 10000 + 4032 && !ended && cancels == 1);

    /* The session down: not sent. */
    reset();
    open_fails = true;
    assert(muse_vm_upload("x/y.jpg", data, 100, 5000, reply, sizeof(reply)) == MUSE_VM_UPLOAD_NOT_SENT);

    /* A piece the session won't take: dropped, the request cancelled. */
    reset();
    send_fails = true;
    assert(muse_vm_upload("x/y.jpg", data, 100, 5000, reply, sizeof(reply)) == MUSE_VM_UPLOAD_DROPPED);
    assert(cancels == 1);

    /* No answer: timed out at the deadline, cancelled; its late answer, during the next upload, changes nothing. */
    reset();
    never_answer = true;
    int64_t start = now_us;
    assert(muse_vm_upload("x/y.jpg", data, 100, 3000, reply, sizeof(reply)) == MUSE_VM_UPLOAD_TIMEOUT);
    assert(now_us - start >= 3000000 && now_us - start < 3100000 && cancels == 1);
    s_old_ctx = s_ctx;
    reset();
    never_answer = true;   /* this one answers only after the stale frame came */
    late_frame = true;
    {
        /* Answer from the wait loop, after the stale frame: run the upload with a short deadline and check it
         * saw neither the stale 500 nor its body. */
        st = muse_vm_upload("x/y.jpg", data, 100, 200, reply, sizeof(reply));
        assert(st == MUSE_VM_UPLOAD_TIMEOUT && !late_frame && reply[0] == 0);
    }
    /* Another upload while one runs: refused as busy, the first unharmed. */
    reset();
    nested = true;
    st = muse_vm_upload("x/y.jpg", data, 5000, 5000, reply, sizeof(reply));
    assert(st == 200 && nested_status == MUSE_VM_UPLOAD_BUSY);

    /* After the body, a 200 whose body reaches 1024 bytes is an answer, its end or not (apps' writes had it so):
     * 1023 aren't yet. Its stream is cancelled, so it holds none of the session's slots. */
    const frame_t long_200[] = { { 200, NULL, 1023, false }, { 0, NULL, 1, false }, { 0, NULL, 0, true } };
    reset();
    play_script(long_200, 3);
    start = now_us;
    st = muse_vm_upload("x/y.jpg", data, 100, 5000, reply, sizeof(reply));
    assert(st == 200 && script_at == 2 && now_us - start < 1000000 && cancels == 1 && reply[0] == 'x');
    /* Any other 2xx is an answer only at its end, however long. */
    const frame_t long_201[] = { { 201, NULL, 1023, false }, { 0, NULL, 1, false }, { 0, NULL, 0, true } };
    reset();
    play_script(long_201, 3);
    st = muse_vm_upload("x/y.jpg", data, 100, 5000, reply, sizeof(reply));
    assert(st == 201 && script_at == 3 && cancels == 0);

    /* No session came for it (a BLE request that waited in vain), its own code and no data: dropped, not a
     * timeout. */
    reset();
    no_session = true;
    assert(muse_vm_upload("x/y.jpg", data, 100, 5000, reply, sizeof(reply)) == MUSE_VM_UPLOAD_DROPPED);

    /* The session's end mid-body (its stream gone, -1, no data): dropped, the rest of the body never sent, nothing
     * opened again; the next upload goes as usual. */
    const frame_t gone[] = { { -1, NULL, 0, true } };
    reset();
    answer_at_byte = 10000;
    play_script(gone, 1);
    st = muse_vm_upload("x/y.jpg", data, len, 5000, reply, sizeof(reply));
    assert(st == MUSE_VM_UPLOAD_DROPPED && body_len < 10000 + 4032 && !ended && opens == 1 && cancels == 0);

    /* A caller's own opener. */
    reset();
    assert(muse_vm_upload_via(open_via, &via_calls, "x/y.jpg", data, 100, 5000, reply, sizeof(reply)) == 200);
    assert(via_calls == 1 && opens == 1);
    free(data);
    puts("ok");
    return 0;
}
