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

/* The Stack-Chan's camera commands (camera_photo.h). */

#include "camera_photo.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boards/stackchan_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "image_fetch.h"
#include "mbedtls/base64.h"
#include "muse_vm_upload.h"
#include "noise_control.h"
#include "photo_store.h"
#include "sdkconfig.h"
#include "stack_monitor.h"

static const char *TAG = "link.camera";

#define PHOTO_HOLD_MS  35000   /* past camera.capture's 30 s */
#define TASK_STACK 8192
#define TASK_PRIORITY 4
/* The upload ends this long after the request at the latest, so the reply still makes camera.capture's 30 s. */
#define UPLOAD_BY_MS 22000
#define UPLOAD_MIN_MS 2000
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
#define TASK_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)   /* the cache stays on while it writes the photo to flash */
#else
#define TASK_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#endif

typedef struct {
    noise_ctrl_session_generation_t generation;
    uint32_t epoch;      /* stackchan_camera_epoch() as the command came: an owner change since ends the job */
    uint32_t store_gen;  /* photo_store_generation() then: the save is refused, under the store's lock, after one */
    uint32_t session;    /* noise_ctrl_session_live() as the command came: the upload goes on it or not at all */
    char *request_id;
    bool (*output_ok)(void);
    bool last;           /* camera.last_photo */
    int width, height;
    int64_t start_us;
} job_t;

/* A job, from its command's start to its result: one at a time, run by the worker, made at the first and parked
 * between jobs (a task that ends would delete itself, which a full internal heap turns into an abort). */
static atomic_flag s_busy = ATOMIC_FLAG_INIT;
static job_t s_job;
static TaskHandle_t s_worker;
/* No job starts from an owner change's start (camera_photo_close) until camera_photo_open, or the restart. */
static atomic_bool s_closed;

static cJSON *error_result(const char *code, const char *message)
{
    cJSON *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "ok", false);
    cJSON *error = cJSON_AddObjectToObject(result, "error");
    cJSON_AddStringToObject(error, "code", code);
    cJSON_AddStringToObject(error, "message", message);
    return result;
}

/* ---- The command's parameters and the reply's words (plain C, tested on the host) ---- */

/* params: none (or null), or an object; its "resolution": absent (or null) for 640x480, else "640x480" or
 * "320x240". */
static bool camera_photo_parse(const cJSON *params, int *w, int *h, const char **message)
{
    *w = STACKCHAN_CAMERA_W;
    *h = STACKCHAN_CAMERA_H;
    if (params && !cJSON_IsNull(params) && !cJSON_IsObject(params)) {
        *message = "params must be an object";
        return false;
    }
    const cJSON *r = params ? cJSON_GetObjectItem(params, "resolution") : NULL;
    if (!r || cJSON_IsNull(r)) return true;
    if (cJSON_IsString(r) && r->valuestring && !strcmp(r->valuestring, "640x480")) return true;
    if (cJSON_IsString(r) && r->valuestring && !strcmp(r->valuestring, "320x240")) {
        *w = STACKCHAN_CAMERA_W / 2;
        *h = STACKCHAN_CAMERA_H / 2;
        return true;
    }
    *message = "resolution must be \"640x480\" or \"320x240\"";
    return false;
}

static const char *store_error(esp_err_t err)
{
    return err == ESP_ERR_NOT_SUPPORTED ? "this unit's partition table has no photo partition (a full flash adds it)"
         : err == ESP_ERR_INVALID_SIZE ? "too large to keep"
         : err == ESP_ERR_INVALID_STATE ? "the gadget is changing hands"
                                        : "the photo couldn't be written to flash";
}

static void upload_error(int status, const char *reply, char *out, size_t cap)
{
    if (status == MUSE_VM_UPLOAD_NOT_SENT) {
        snprintf(out, cap, "not connected to Muse's files");
    } else if (status == MUSE_VM_UPLOAD_TIMEOUT) {
        snprintf(out, cap, "the upload timed out");
    } else if (status == MUSE_VM_UPLOAD_NO_MEMORY) {
        snprintf(out, cap, "out of memory for the upload");
    } else if (status == MUSE_VM_UPLOAD_BUSY) {
        snprintf(out, cap, "Muse's files are busy with another upload");
    } else if (status < 0) {
        snprintf(out, cap, "the connection dropped during the upload");
    } else {
        snprintf(out, cap, "Muse's files answered HTTP %d%s%.80s", status, reply[0] ? ": " : "", reply);
    }
}

/* ---- end of the host-tested part ---- */

/* The JPEG as base64, in PSRAM: NULL if there's no room. */
static char *base64(const uint8_t *data, size_t len)
{
    size_t cap = (len + 2) / 3 * 4 + 1, out = 0;
    char *b64 = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (b64 && mbedtls_base64_encode((unsigned char *)b64, cap, &out, data, len) != 0) {
        free(b64);
        b64 = NULL;
    }
    return b64;
}

/* The photo's reply, NULL if any of it couldn't be allocated (never a reply without its photo). */
static cJSON *photo_result(const char *b64, int w, int h, int quality, size_t bytes, cJSON **payload)
{
    cJSON *result = cJSON_CreateObject();
    *payload = result ? cJSON_AddObjectToObject(result, "payload") : NULL;
    bool ok = *payload && cJSON_AddBoolToObject(result, "ok", true)
              && cJSON_AddStringToObject(*payload, "format", "jpeg-base64")
              && cJSON_AddStringToObject(*payload, "data_base64", b64)
              && cJSON_AddNumberToObject(*payload, "width", w) && cJSON_AddNumberToObject(*payload, "height", h)
              && cJSON_AddNumberToObject(*payload, "quality", quality)
              && cJSON_AddNumberToObject(*payload, "bytes", (double)bytes);
    if (!ok) {
        cJSON_Delete(result);
        return NULL;
    }
    return result;
}

/* The job's owner still the gadget's: checked before the photo is kept or sent, as the upload opens, and as the
 * result is handed to the session. */
static bool ours(const job_t *j)
{
    return stackchan_camera_epoch() == j->epoch;
}

typedef struct {
    uint32_t session;
    const job_t *job;
} upload_to_t;

static int64_t open_on_session(void *arg, const char *verb, const char *route, const char *const *headers,
                               bool end_body, void (*cb)(void *ctx, int status, const uint8_t *data, size_t len,
                                                         bool end),
                               void *ctx)
{
    const upload_to_t *to = arg;
    if (!ours(to->job)) return 0;   /* the owner changed since: no upload opens */
    return noise_ctrl_req_open_bound_hdr(to->session, false, verb, route, headers, end_body, cb, NULL, ctx);
}

static cJSON *changing_hands(void)
{
    return error_result("unavailable", "the gadget is changing hands");
}

static cJSON *capture_job(const job_t *j)
{
    camera_frame_t frame;
    esp_err_t err = stackchan_camera_take(j->width, j->height, j->epoch, &frame);
    if (err != ESP_OK) {
        /* Its cause, and that the camera's off until a restart if this capture left it so (the message is what a
         * Link client gets). */
        bool off = err != ESP_ERR_INVALID_RESPONSE && stackchan_camera_stuck();
        char message[128];   /* the longest cause (99 bytes with "; " and the restart warning) fits */
        snprintf(message, sizeof(message), "%s%s%s", stackchan_camera_error(err), off ? "; " : "",
                 off ? stackchan_camera_error(ESP_ERR_INVALID_RESPONSE) : "");
        return error_result(err == ESP_ERR_INVALID_STATE ? "busy" : "camera_capture_failed", message);
    }
    int quality = stackchan_camera_quality(&frame);
    /* Not between the bands of a picture still downloading (display.draw_file or draw_url, a session's image): its next
     * band would wipe the photo and the rows drawn so far, and the picture would end up part drawn. The download's
     * slot, held while the photo goes up, keeps one from starting meanwhile. */
    bool shown = image_fetch_claim();
    if (shown) {
        shown = stackchan_camera_show(&frame, j->epoch);
        image_fetch_release();
    }
    photo_store_meta_t meta = { .width = frame.width, .height = frame.height, .quality = quality,
                                .taken_unix = photo_store_now_unix() };
    esp_err_t stored = ours(j) ? photo_store_save_for(frame.jpeg, frame.len, &meta, j->store_gen)
                               : ESP_ERR_INVALID_STATE;
    /* Camera output goes only where it may: the proof can go while the camera runs, the owner too. */
    bool out_ok = j->output_ok() && ours(j);
    char path[128], why[160] = "";
    snprintf(path, sizeof(path), "%s/%s", muse_vm_gadget_dir(), CAMERA_PHOTO_FILE);
    bool uploaded = false;
    if (out_ok) {
        int left_ms = UPLOAD_BY_MS - (int)((esp_timer_get_time() - j->start_us) / 1000);
        if (left_ms < UPLOAD_MIN_MS) {
            snprintf(why, sizeof(why), "no time left for the upload");
        } else {
            /* On the session the command came on, or none: never another VM's that came since. */
            char reply[128];
            upload_to_t to = { .session = j->session, .job = j };
            int status = muse_vm_upload_via(open_on_session, &to, path, frame.jpeg, frame.len, left_ms, reply,
                                            sizeof(reply));
            uploaded = status >= 200 && status < 300;
            if (!uploaded) upload_error(status, reply, why, sizeof(why));
        }
    }
    out_ok = out_ok && j->output_ok() && ours(j);   /* again after the upload: the reply is output too */
    char *b64 = out_ok ? base64(frame.jpeg, frame.len) : NULL;
    size_t bytes = frame.len;
    int w = frame.width, h = frame.height;
    camera_release(&frame);
    if (!out_ok) {
        return error_result("proof_required", "camera output needs this connection's token proof");
    }
    if (!b64) {
        return error_result("out_of_memory", "camera memory allocation failed");
    }
    cJSON *payload;
    cJSON *result = photo_result(b64, w, h, quality, bytes, &payload);
    free(b64);
    bool ok = result && cJSON_AddBoolToObject(payload, "shown", shown)
              && cJSON_AddBoolToObject(payload, "stored", stored == ESP_OK)
              && (stored == ESP_OK || cJSON_AddStringToObject(payload, "store_error", store_error(stored)))
              && (uploaded ? cJSON_AddStringToObject(payload, "file", path) != NULL
                           : cJSON_AddNullToObject(payload, "file") && cJSON_AddStringToObject(payload, "upload_error",
                                                                                               why));
    if (!ok) {
        cJSON_Delete(result);
        return error_result("out_of_memory", "no memory for the reply");
    }
    if (stackchan_camera_stuck() && !cJSON_AddStringToObject(payload, "camera_warning", stackchan_camera_error(
                                                                     ESP_ERR_INVALID_RESPONSE))) {
        cJSON_Delete(result);
        return error_result("out_of_memory", "no memory for the reply");
    }
    ESP_LOGI(TAG, "camera.capture: %dx%d, quality %d, %u bytes; %s, %s, %s in %d ms", w, h, quality, (unsigned)bytes,
             shown ? "shown" : "not shown", stored == ESP_OK ? "kept" : "not kept", uploaded ? "uploaded" : why,
             (int)((esp_timer_get_time() - j->start_us) / 1000));
    return result;
}

static cJSON *last_job(const job_t *j)
{
    uint8_t *jpeg = NULL;
    size_t len = 0;
    photo_store_meta_t meta;
    int64_t age = -1;
    esp_err_t err = photo_store_load(&jpeg, &len, &meta, &age);
    if (err != ESP_OK) {
        return err == ESP_ERR_NOT_SUPPORTED ? error_result("no_storage", store_error(err))
             : err == ESP_ERR_NOT_FOUND ? error_result("no_photo", "no photo kept yet: camera.capture takes one")
             : err == ESP_ERR_INVALID_STATE ? error_result("unavailable", "the gadget is changing hands")
             : err == ESP_ERR_NO_MEM ? error_result("out_of_memory", "no memory for the photo")
                                     : error_result("read_failed", "the photo couldn't be read from flash");
    }
    bool out_ok = j->output_ok();
    char *b64 = out_ok ? base64(jpeg, len) : NULL;
    free(jpeg);
    if (!out_ok) {
        return error_result("proof_required", "camera output needs this connection's token proof");
    }
    if (!b64) {
        return error_result("out_of_memory", "no memory for the photo");
    }
    cJSON *payload;
    cJSON *result = photo_result(b64, meta.width, meta.height, meta.quality, len, &payload);
    free(b64);
    if (!result || !(age >= 0 ? cJSON_AddNumberToObject(payload, "age_s", (double)age)
                              : cJSON_AddNullToObject(payload, "age_s"))) {
        cJSON_Delete(result);
        return error_result("out_of_memory", "no memory for the reply");
    }
    return result;
}

/* The worker: a job each time it's woken. On the gadget the wait never ends without one. */
static void worker(void *arg)
{
    (void)arg;
    while (ulTaskNotifyTake(pdTRUE, portMAX_DELAY)) {
        job_t *j = &s_job;
        cJSON *result = j->last ? last_job(j) : capture_job(j);
        if (!ours(j)) {
            cJSON_Delete(result);   /* the owner changed while it ran: none of it goes, whatever it was */
            result = changing_hands();
        }
        /* Handed to the session, which takes it: from here it follows the link's result rules (its session, or on BLE
         * one reopened under the same pairing) and may still reach the Muse that asked before an owner change
         * closes the connection. */
        noise_ctrl_send_command_result(j->generation, j->request_id, result);
        noise_ctrl_task_hold(NOISE_TASK_WAIT_PHOTO, 0);   /* the result is owed traffic now */
        free(j->request_id);
        j->request_id = NULL;
        stack_monitor_record(NULL);
        /* Free for the next command first: one that comes while the tidy erases runs right after it, not "busy". */
        atomic_flag_clear(&s_busy);
        photo_store_tidy();   /* what an older photo left in flash, now the reply is on its way */
    }
}

static cJSON *start(job_t *job, const char *request_id)
{
    /* The epoch first: an owner change that closes after it ends the job; one that closed before refuses it. */
    job->epoch = stackchan_camera_epoch();
    job->store_gen = photo_store_generation();
    if (atomic_load(&s_closed)) {
        return changing_hands();
    }
    if (atomic_flag_test_and_set(&s_busy)) {
        return error_result("busy", "the camera is busy with another photo; try again in a few seconds");
    }
    cJSON *async = cJSON_CreateObject();
    char *id = request_id ? strdup(request_id) : NULL;   /* whole, however long */
    if (!async || !cJSON_AddBoolToObject(async, "_async", true) || !id) {
        cJSON_Delete(async);
        free(id);
        atomic_flag_clear(&s_busy);
        return error_result("out_of_memory", "failed to allocate camera request");
    }
    if (!s_worker && xTaskCreateWithCaps(worker, "camera_photo", TASK_STACK, NULL, TASK_PRIORITY, &s_worker,
                                         TASK_CAPS) != pdPASS) {
        s_worker = NULL;
        cJSON_Delete(async);
        free(id);
        atomic_flag_clear(&s_busy);
        return error_result("out_of_memory", "failed to start camera capture");
    }
    s_job = *job;
    s_job.request_id = id;
    s_job.session = noise_ctrl_session_live();   /* the command's own: it runs on the session task */
    s_job.start_us = esp_timer_get_time();
    /* A device session over BLE stays up until the result is on its way (its idle close would end it mid-photo). */
    noise_ctrl_task_hold(NOISE_TASK_WAIT_PHOTO, PHOTO_HOLD_MS);
    xTaskNotifyGive(s_worker);
    return async;
}

cJSON *camera_photo_capture(const cJSON *params, const char *request_id,
                            noise_ctrl_session_generation_t generation, bool (*output_ok)(void))
{
    job_t j = { .generation = generation, .output_ok = output_ok };
    const char *message = NULL;
    if (!camera_photo_parse(params, &j.width, &j.height, &message)) {
        return error_result("invalid_params", message);
    }
    return start(&j, request_id);
}

cJSON *camera_photo_last(const char *request_id, noise_ctrl_session_generation_t generation,
                         bool (*output_ok)(void))
{
    job_t j = { .generation = generation, .output_ok = output_ok, .last = true };
    return start(&j, request_id);
}

void camera_photo_close(void)
{
    atomic_store(&s_closed, true);
    stackchan_camera_revoke();
}

void camera_photo_open(void)
{
    stackchan_camera_revoke();   /* a new epoch for the new owner: nothing from before the change is theirs */
    atomic_store(&s_closed, false);
}
