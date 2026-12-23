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

/* main/camera_photo.c for test_camera_photo.py, against a fake camera, photo
 * store, upload and session: one job at a time (another is refused as busy)
 * on one parked worker, the resolution's two values, the reply's payload (the
 * JPEG itself, its size and quality, and where it went), an upload or a store
 * that fails leaving the capture a success that says so, the upload only on
 * the session the command came on, camera output only while the proof holds,
 * a request id kept whole, no photo shown between the bands of a picture
 * still downloading, and camera.last_photo's answers. */
#include <assert.h>
#include <string.h>

#include "camera_photo_fakes.h"
#include "camera_photo.h"
#include "boards/stackchan_camera.h"
#include "muse_vm_upload.h"
#include "photo_store.h"
#include "stack_monitor.h"

static int64_t now_us;
static TaskFunction_t task_fn;
static int tasks, pending;
static uint32_t live_session = 5, live_after_take, bound_session;
static bool task_fails, proof = true, proof_after_capture = true;
static int take_w, take_h, takes, releases, shows, saves, uploads, loads;
static esp_err_t take_err = ESP_OK, save_err = ESP_OK, load_err = ESP_OK;
static int64_t take_us = 2000000, load_age = 42;
static int upload_status = 200, upload_timeout;
static char upload_path[160], upload_reply[64];
static size_t upload_len;
static uint8_t jpeg[3000];
static cJSON *sent;
static char sent_id[160];
static noise_ctrl_session_generation_t sent_gen;

int64_t esp_timer_get_time(void)
{
    return now_us;
}

BaseType_t xTaskCreateWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, int priority,
                               TaskHandle_t *handle, uint32_t caps)
{
    assert(!strcmp(name, "camera_photo") && stack >= 8192 && priority > 0 && handle && !arg);
    assert(caps & MALLOC_CAP_SPIRAM);   /* the Stack-Chan's code runs from PSRAM: the cache stays on for flash */
    if (task_fails) return 0;
    task_fn = fn;
    *handle = (TaskHandle_t)&task_fn;
    tasks++;
    return pdPASS;
}

void xTaskNotifyGive(TaskHandle_t task)
{
    assert(task == (TaskHandle_t)&task_fn);
    pending++;
}

/* The worker's wait: the job it was woken for; then, on the host, 0 to end its loop (on the gadget it waits). */
uint32_t ulTaskNotifyTake(BaseType_t clear, uint32_t ticks)
{
    assert(clear == pdTRUE && ticks == portMAX_DELAY);
    uint32_t n = (uint32_t)pending;
    pending = 0;
    return n;
}

uint32_t noise_ctrl_session_live(void)
{
    return live_session;
}

/* What the uploader hands its opener (muse_vm_upload.c: its frame callback and its generation's context). */
static void upload_cb(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    (void)ctx;
    (void)status;
    (void)data;
    (void)len;
    (void)end;
}
static int upload_ctx;
static const char *const upload_headers[] = { "x-sentinel", "1", NULL };

int64_t noise_ctrl_req_open_bound_hdr(uint32_t session, bool gadget_api, const char *verb, const char *path,
                                      const char *const *headers, bool end_body, noise_ctrl_req_cb cb,
                                      noise_ctrl_req_hdr_cb hdr_cb, void *ctx)
{
    /* The uploader's own callback, context and headers, as they came: the real layer refuses a call without them. */
    assert(cb == upload_cb && ctx == &upload_ctx && headers == upload_headers);
    assert(!gadget_api && !strcmp(verb, "POST") && !strcmp(path, "/fs/upload") && !end_body && !hdr_cb);
    bound_session = session;
    return session && session == live_session ? 42 : 0;   /* none, or another session since: refused */
}

void stack_monitor_record(stack_monitor_t *state)
{
    (void)state;
}

int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = (slen + 2) / 3 * 4;
    if (dlen < n + 1) return -1;
    char *o = (char *)dst;
    for (size_t i = 0; i < slen; i += 3) {
        uint32_t v = (uint32_t)src[i] << 16 | (i + 1 < slen ? src[i + 1] << 8 : 0) | (i + 2 < slen ? src[i + 2] : 0);
        *o++ = abc[v >> 18 & 63];
        *o++ = abc[v >> 12 & 63];
        *o++ = i + 1 < slen ? abc[v >> 6 & 63] : '=';
        *o++ = i + 2 < slen ? abc[v & 63] : '=';
    }
    *o = 0;
    *olen = n;
    return 0;
}

/* ---- the camera, the store, the upload and the session ---- */

/* The owner's epoch, and an owner change (camera_photo_close) at a step: the take, the upload, the load. A first
 * setup's reopening (camera_photo_open) right after it, with reopen_too. */
static uint32_t epoch = 3;
static int revokes;
static bool close_in_take, close_in_upload, close_in_load, reopen_too, proof_lost_in_upload, close_before_open;
/* The store's owner changes (photo_store_generation()), and one between the take and the save. */
static uint32_t store_gen = 11;
static bool store_changes_in_take;

uint32_t stackchan_camera_epoch(void)
{
    return epoch;
}

void stackchan_camera_revoke(void)
{
    epoch++;
    revokes++;
}

static void owner_change(void)
{
    camera_photo_close();
    if (reopen_too) camera_photo_open();
}

esp_err_t stackchan_camera_take(int width, int height, uint32_t job_epoch, camera_frame_t *frame)
{
    assert(job_epoch == epoch);   /* the job's own, from its command */
    takes++;
    if (store_changes_in_take) store_gen++;   /* closed and open again, the camera's epoch as it was */
    take_w = width;
    take_h = height;
    now_us += take_us;
    memset(frame, 0, sizeof(*frame));
    if (take_err != ESP_OK) return take_err;
    if (!proof_after_capture) proof = false;
    if (live_after_take) live_session = live_after_take;   /* the session replaced while the camera ran */
    if (close_in_take) owner_change();
    for (size_t i = 0; i < sizeof(jpeg); i++) jpeg[i] = (uint8_t)(i * 7 + width);
    *frame = (camera_frame_t){ .jpeg = jpeg, .len = sizeof(jpeg), .width = width, .height = height, .priv = jpeg };
    return ESP_OK;
}

int stackchan_camera_quality(const camera_frame_t *frame)
{
    assert(frame->priv == jpeg);
    return frame->width == 640 ? 85 : 100;
}

/* The one-download slot (image_fetch.h): held by a picture downloading band by band (display.draw_file, a
 * session's image), and by whoever claims it. */
static bool downloading, slot_held;
static int claims;
bool image_fetch_claim(void)
{
    if (downloading || slot_held) return false;
    slot_held = true;
    claims++;
    return true;
}

void image_fetch_release(void)
{
    assert(slot_held && !downloading);   /* only the camera's own claim */
    slot_held = false;
}

bool stackchan_camera_show(const camera_frame_t *frame, uint32_t job_epoch)
{
    assert(frame->priv == jpeg);
    /* Never between a download's bands: the slot is the camera's while the photo goes up, so none starts. */
    assert(slot_held && !downloading);
    if (job_epoch != epoch) return false;
    shows++;
    return true;
}

const char *stackchan_camera_error(esp_err_t err)
{
    return err == ESP_ERR_TIMEOUT ? "camera sent no frame"
         : err == ESP_ERR_INVALID_RESPONSE ? "camera stuck: restart the device" : "camera capture failed";
}

static bool stuck;
bool stackchan_camera_stuck(void)
{
    return stuck;
}

void camera_release(camera_frame_t *frame)
{
    assert(frame->priv == jpeg);
    releases++;
    memset(frame, 0, sizeof(*frame));
}

uint32_t photo_store_generation(void)
{
    return store_gen;
}

esp_err_t photo_store_save_for(const uint8_t *data, size_t len, const photo_store_meta_t *meta, uint32_t generation)
{
    if (generation != store_gen) return ESP_ERR_INVALID_STATE;   /* as the store refuses it, under its lock */
    assert(data == jpeg && len == sizeof(jpeg) && meta->width == take_w && meta->height == take_h);
    assert(meta->quality == (take_w == 640 ? 85 : 100) && meta->taken_unix == 1797650000);
    saves++;
    return save_err;
}

esp_err_t photo_store_load(uint8_t **out, size_t *len, photo_store_meta_t *meta, int64_t *age_s)
{
    loads++;
    *out = NULL;
    *len = 0;
    if (close_in_load) owner_change();
    if (load_err != ESP_OK) return load_err;
    *out = malloc(5);
    memcpy(*out, "hello", 5);
    *len = 5;
    *meta = (photo_store_meta_t){ .width = 320, .height = 240, .quality = 95, .taken_unix = 0 };
    *age_s = load_age;
    return ESP_OK;
}

int64_t photo_store_now_unix(void)
{
    return 1797650000;
}

/* A capture asked for while the last job's tidy runs (the worker's, after its reply went). */
static bool capture_in_tidy, tidy_capture_async;
static bool output_ok(void);
static bool is_async(cJSON *r);
void photo_store_tidy(void)
{
    if (!capture_in_tidy) return;
    capture_in_tidy = false;
    assert(sent && cJSON_IsTrue(cJSON_GetObjectItem(sent, "ok")));   /* the last job's reply went first */
    cJSON_Delete(sent);
    sent = NULL;
    tidy_capture_async = is_async(camera_photo_capture(NULL, "req-1", 7, output_ok));
}

const char *muse_vm_gadget_dir(void)
{
    return "workspace/gadgets/devices/MuseGadget-A1B2C3";
}

int muse_vm_upload_via(muse_vm_open_fn open, void *open_arg, const char *path, const uint8_t *data, size_t len,
                       int timeout_ms, char *reply, size_t reply_cap)
{
    assert(proof);   /* camera output goes nowhere without it */
    reply[0] = 0;
    if (close_before_open) owner_change();   /* after the job's last check, before the upload opens */
    if (!open(open_arg, "POST", "/fs/upload", upload_headers, false, upload_cb, &upload_ctx)) {
        return MUSE_VM_UPLOAD_NOT_SENT;
    }
    uploads++;
    if (close_in_upload) owner_change();
    if (proof_lost_in_upload) proof = false;   /* a failed re-proof while it ran */
    snprintf(upload_path, sizeof(upload_path), "%s", path);
    upload_len = len;
    upload_timeout = timeout_ms;
    assert(data == jpeg);
    snprintf(reply, reply_cap, "%s", upload_reply);
    return upload_status;
}

/* The session's hold for the photo: from the command until its result goes. */
static uint32_t photo_hold_ms;
void noise_ctrl_task_hold(noise_task_t kind, uint32_t ms)
{
    assert(kind == NOISE_TASK_WAIT_PHOTO);
    assert(ms == 0 ? sent != NULL : !sent && ms >= 30000);   /* set before the result, ended once it's sent */
    photo_hold_ms = ms;
}

void noise_ctrl_send_command_result(noise_ctrl_session_generation_t gen, const char *request_id, cJSON *result)
{
    assert(!sent && photo_hold_ms >= 30000);   /* held until now */
    sent = result;
    sent_gen = gen;
    snprintf(sent_id, sizeof(sent_id), "%s", request_id);
}

static bool output_ok(void)
{
    return proof;
}

/* ---- the checks ---- */

static void clear(void)
{
    assert(photo_hold_ms == 0);   /* no session held once a job is done */
    cJSON_Delete(sent);
    sent = NULL;
    takes = releases = shows = saves = uploads = loads = 0;
    live_session = 5;
    live_after_take = bound_session = 0;
    upload_path[0] = upload_reply[0] = 0;
    take_err = save_err = load_err = ESP_OK;
    upload_status = 200;
    take_us = 2000000;
    proof = proof_after_capture = true;
}

static bool is_async(cJSON *r)
{
    bool async = cJSON_IsTrue(cJSON_GetObjectItem(r, "_async"));
    cJSON_Delete(r);
    return async;
}

static const char *code_of(cJSON *r)
{
    static char code[64];
    const cJSON *e = cJSON_GetObjectItem(r, "error");
    snprintf(code, sizeof(code), "%s", e ? cJSON_GetObjectItem(e, "code")->valuestring : "");
    return code;
}

/* The job the last command started, run as the woken worker would. */
static void run(void)
{
    assert(task_fn && tasks == 1 && pending == 1);
    task_fn(NULL);
    assert(sent && sent_gen == 7 && !strncmp(sent_id, "req-1", 5) && pending == 0);
}

static const cJSON *payload(void)
{
    assert(cJSON_IsTrue(cJSON_GetObjectItem(sent, "ok")));
    return cJSON_GetObjectItem(sent, "payload");
}

static const char *str(const cJSON *o, const char *key)
{
    const cJSON *s = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(s) ? s->valuestring : NULL;
}

static double num(const cJSON *o, const char *key)
{
    return cJSON_GetObjectItem(o, key)->valuedouble;
}

static cJSON *params(const char *json)
{
    return json ? cJSON_Parse(json) : NULL;
}

int main(void)
{
    /* A worker that won't start: out of memory, and the camera free for the next. */
    task_fails = true;
    cJSON *first = camera_photo_capture(NULL, "req-1", 7, output_ok);
    assert(!strcmp(code_of(first), "out_of_memory") && tasks == 0);
    cJSON_Delete(first);
    task_fails = false;

    /* The resolution's values: absent or null is 640x480; anything else but the two is refused with no job, and so
     * are params that aren't an object (as they come from the session: not taken for none). */
    const char *bad[] = { "{\"resolution\":\"1024x768\"}", "{\"resolution\":320}", "{\"resolution\":\"320X240\"}",
                          "{\"resolution\":\"\"}", "320", "\"320x240\"", "[\"320x240\"]", "true" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        cJSON *p = params(bad[i]);
        cJSON *r = camera_photo_capture(p, "req-1", 7, output_ok);
        assert(!strcmp(code_of(r), "invalid_params") && tasks == 0);
        cJSON_Delete(r);
        cJSON_Delete(p);
    }

    /* A capture: one job, and another command while it runs is refused as busy, capture or last photo alike. */
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)) && tasks == 1);
    cJSON *r = camera_photo_capture(NULL, "req-2", 7, output_ok);
    assert(!strcmp(code_of(r), "busy") && tasks == 1);
    cJSON_Delete(r);
    r = camera_photo_last("req-2", 7, output_ok);
    assert(!strcmp(code_of(r), "busy") && tasks == 1);
    cJSON_Delete(r);
    run();
    /* Its reply: the JPEG itself, its size and quality; shown, kept, and written to the gadget's folder. */
    {
        const cJSON *p = payload();
        assert(take_w == 640 && take_h == 480 && takes == 1 && shows == 1 && saves == 1 && releases == 1);
        assert(!strcmp(str(p, "format"), "jpeg-base64"));
        char want[sizeof(jpeg) * 2];
        size_t n;
        assert(mbedtls_base64_encode((unsigned char *)want, sizeof(want), &n, jpeg, sizeof(jpeg)) == 0);
        assert(!strcmp(str(p, "data_base64"), want));
        assert(num(p, "width") == 640 && num(p, "height") == 480 && num(p, "quality") == 85);
        assert(num(p, "bytes") == sizeof(jpeg));
        assert(cJSON_IsTrue(cJSON_GetObjectItem(p, "shown")) && cJSON_IsTrue(cJSON_GetObjectItem(p, "stored")));
        assert(!strcmp(str(p, "file"), "workspace/gadgets/devices/MuseGadget-A1B2C3/camera/photo.jpg"));
        assert(!strcmp(upload_path, str(p, "file")) && upload_len == sizeof(jpeg) && bound_session == 5);
        assert(upload_timeout == 22000 - 2000);   /* what's left of the 22 s the upload may take, from the request */
        assert(!cJSON_GetObjectItem(p, "upload_error") && !cJSON_GetObjectItem(p, "store_error"));
        assert(claims == 1 && !slot_held);   /* the download slot claimed for the photo, and back once it was up */
    }
    clear();

    /* A photo taken while Muse's picture is still downloading isn't shown over it: that picture's rows stay (a
     * preview between its bands would wipe them), and the slot stays the download's. Kept and sent as ever. */
    downloading = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(shows == 0 && takes == 1 && saves == 1 && uploads == 1);
    assert(cJSON_IsFalse(cJSON_GetObjectItem(payload(), "shown")) && str(payload(), "data_base64"));
    assert(cJSON_IsTrue(cJSON_GetObjectItem(payload(), "stored")) && str(payload(), "file"));
    downloading = false;
    clear();

    /* The next is taken once the last has answered; 320x240 asked for by name. */
    cJSON *p = params("{\"resolution\":\"320x240\"}");
    assert(is_async(camera_photo_capture(p, "req-1", 7, output_ok)));
    cJSON_Delete(p);
    run();
    assert(take_w == 320 && take_h == 240 && num(payload(), "quality") == 100);
    clear();
    p = params("{\"resolution\":null}");
    assert(is_async(camera_photo_capture(p, "req-1", 7, output_ok)));
    cJSON_Delete(p);
    run();
    assert(take_w == 640);
    clear();

    /* An upload that fails leaves the capture a success that says so: no file, and why. */
    upload_status = 403;
    snprintf(upload_reply, sizeof(upload_reply), "denied");
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(cJSON_IsNull(cJSON_GetObjectItem(payload(), "file")));
    assert(!strcmp(str(payload(), "upload_error"), "Muse's files answered HTTP 403: denied"));
    assert(str(payload(), "data_base64") && cJSON_IsTrue(cJSON_GetObjectItem(payload(), "stored")));
    clear();
    upload_status = MUSE_VM_UPLOAD_NOT_SENT;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(!strcmp(str(payload(), "upload_error"), "not connected to Muse's files"));
    clear();

    /* A capture that leaves too little of the time for the upload skips it. */
    take_us = 21000000;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(uploads == 0 && !strcmp(str(payload(), "upload_error"), "no time left for the upload"));
    clear();

    /* A store that fails (an older table without the partition) too: kept false, and why. */
    save_err = ESP_ERR_NOT_SUPPORTED;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(cJSON_IsFalse(cJSON_GetObjectItem(payload(), "stored")) && strstr(str(payload(), "store_error"), "partition"));
    assert(uploads == 1 && str(payload(), "file"));
    clear();

    /* A capture that fails: its error, nothing kept or sent anywhere. */
    take_err = ESP_ERR_TIMEOUT;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "camera_capture_failed") && saves == 0 && uploads == 0 && releases == 0);
    assert(!strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(sent, "error"), "message")->valuestring,
                   "camera sent no frame"));
    clear();

    /* The proof gone while the camera ran: the photo goes nowhere (no upload, no data), only the error. */
    proof_after_capture = false;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "proof_required") && uploads == 0 && releases == 1);
    assert(!cJSON_GetObjectItem(sent, "payload"));
    clear();

    /* The session replaced while the camera ran (another VM, say): the photo isn't uploaded to it. */
    live_after_take = 6;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(bound_session == 5 && uploads == 0 && cJSON_IsNull(cJSON_GetObjectItem(payload(), "file")));
    assert(!strcmp(str(payload(), "upload_error"), "not connected to Muse's files"));
    clear();

    /* A request id of any length answers whole. */
    char long_id[121];
    memset(long_id, 'q', sizeof(long_id) - 1);
    memcpy(long_id, "req-1", 5);
    long_id[sizeof(long_id) - 1] = 0;
    assert(is_async(camera_photo_capture(NULL, long_id, 7, output_ok)));
    run();
    assert(!strcmp(sent_id, long_id));
    clear();

    /* A capture asked for during the last one's tidy: taken (not "busy"), and run once the tidy is done. */
    capture_in_tidy = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(tidy_capture_async && takes == 2 && cJSON_IsTrue(cJSON_GetObjectItem(sent, "ok")));
    clear();

    /* A capture that failed and left the camera off until a restart: its cause, and the warning. */
    take_err = ESP_ERR_TIMEOUT;
    stuck = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    {
        const cJSON *e = cJSON_GetObjectItem(sent, "error");
        assert(!strcmp(code_of(sent), "camera_capture_failed"));
        assert(!strcmp(cJSON_GetObjectItem(e, "message")->valuestring,
                       "camera sent no frame; camera stuck: restart the device"));
    }
    stuck = false;
    clear();

    /* A camera that couldn't be put back into reset: the photo, and a warning that says so. */
    stuck = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(str(payload(), "data_base64") && !strcmp(str(payload(), "camera_warning"), "camera stuck: restart the device"));
    stuck = false;
    clear();

    /* One worker for every job: made once, parked between them. */
    assert(tasks == 1);

    /* camera.last_photo: the one kept, with its age; none kept; no partition. Never a new photo. */
    assert(is_async(camera_photo_last("req-1", 7, output_ok)));
    run();
    assert(takes == 0 && loads == 1 && !strcmp(str(payload(), "data_base64"), "aGVsbG8="));
    assert(num(payload(), "width") == 320 && num(payload(), "quality") == 95 && num(payload(), "age_s") == 42);
    clear();
    load_age = -1;
    assert(is_async(camera_photo_last("req-1", 7, output_ok)));
    run();
    assert(cJSON_IsNull(cJSON_GetObjectItem(payload(), "age_s")));
    clear();
    load_err = ESP_ERR_NOT_FOUND;
    assert(is_async(camera_photo_last("req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "no_photo"));
    clear();
    load_err = ESP_ERR_NOT_SUPPORTED;
    assert(is_async(camera_photo_last("req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "no_storage"));
    clear();
    proof = false;
    assert(is_async(camera_photo_last("req-1", 7, output_ok)));
    proof = false;
    run();
    assert(!strcmp(code_of(sent), "proof_required"));
    clear();

    /* An owner change while the camera runs (a forget), a first setup's reopening right after it too: the photo
     * isn't shown, kept, sent or answered, the camera told first. */
    close_in_take = reopen_too = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "unavailable") && !cJSON_GetObjectItem(sent, "payload") && revokes == 2);
    assert(shows == 0 && saves == 0 && uploads == 0 && releases == 1);
    close_in_take = reopen_too = false;
    clear();
    /* Just before the upload opens: none opens, and no photo is answered. */
    close_before_open = reopen_too = true;
    bound_session = 0;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "unavailable") && uploads == 0 && bound_session == 0);
    close_before_open = reopen_too = false;
    clear();
    /* The store changing hands between the take and the save (closed and open again): the photo isn't kept, under
     * the store's lock; it's still answered (the camera's owner is the same). */
    store_changes_in_take = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    {
        const cJSON *p = cJSON_GetObjectItem(sent, "payload");
        assert(cJSON_IsFalse(cJSON_GetObjectItem(p, "stored")) && saves == 0);
        assert(!strcmp(cJSON_GetObjectItem(p, "store_error")->valuestring, "the gadget is changing hands"));
    }
    store_changes_in_take = false;
    clear();
    /* During the upload: it goes on to the session it was bound to, but no photo is answered. */
    close_in_upload = reopen_too = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "unavailable") && !cJSON_GetObjectItem(sent, "payload") && uploads == 1);
    close_in_upload = reopen_too = false;
    clear();
    /* The proof gone during the upload: the reply carries no photo; the camera's free for the next. */
    proof_lost_in_upload = true;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "proof_required") && !cJSON_GetObjectItem(sent, "payload") && uploads == 1);
    assert(releases == 1);
    proof_lost_in_upload = false;
    proof = true;
    clear();
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(cJSON_IsTrue(cJSON_GetObjectItem(sent, "ok")));
    clear();
    /* A session of 0 (none bound) is refused, as the real layer does: no upload, the photo still answered. */
    live_session = 0;
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(uploads == 0 && cJSON_IsNull(cJSON_GetObjectItem(cJSON_GetObjectItem(sent, "payload"), "file")));
    clear();
    /* During a last photo's load: none of it is answered. */
    close_in_load = reopen_too = true;
    assert(is_async(camera_photo_last("req-1", 7, output_ok)));
    run();
    assert(!strcmp(code_of(sent), "unavailable") && !cJSON_GetObjectItem(sent, "payload") && loads == 1);
    close_in_load = reopen_too = false;
    clear();
    /* From an owner change's start until it opens again (a first setup's), no job starts; then they do. */
    camera_photo_close();
    r = camera_photo_capture(NULL, "req-1", 7, output_ok);
    assert(!strcmp(code_of(r), "unavailable") && pending == 0);
    cJSON_Delete(r);
    r = camera_photo_last("req-1", 7, output_ok);
    assert(!strcmp(code_of(r), "unavailable") && pending == 0);
    cJSON_Delete(r);
    camera_photo_open();
    assert(is_async(camera_photo_capture(NULL, "req-1", 7, output_ok)));
    run();
    assert(str(payload(), "data_base64") && shows == 1);
    clear();
    puts("ok");
    return 0;
}
