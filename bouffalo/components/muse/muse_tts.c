#include "muse_tts.h"
#include "muse_audio.h"
#include "muse_display.h"
#include "muse_platform.h"
#include "private_config.h"
#include "lfs_kv.h"
#include "task.h"
#include "queue.h"
#include "mm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef MUSE_TTS_URL
#define MUSE_TTS_URL ""
#endif
#define TTS_MAGIC 0x54545331U
typedef struct {
    uint32_t magic;
    char url[384];
    bool automatic;
} config_t;
typedef struct {
    uint32_t epoch, scene;
    unsigned page_count;
    uint16_t ends[MUSE_DISPLAY_MAX_PAGES];
    char text[2049];
} speech_t;
static config_t config;
static QueueHandle_t queue;
static SemaphoreHandle_t config_lock;
static TaskHandle_t worker_task;
static StaticTask_t tcb;
static StackType_t stack[8192] __attribute__((section(".psram_noinit"), aligned(64)));
static volatile uint32_t epoch = 1, active_epoch, played, completed, failed;
static volatile uint32_t chunk_played, segments_played, first_audio_ms;
static volatile uint32_t outstanding;
static const char *phase = "idle", *last_error = "";
static const char *playback_error;
static bool valid_url(const char *s)
{
    return s && strlen(s) < 384 && !strpbrk(s, "\r\n\t #@") &&
           ((!strncmp(s, "http://", 7) && s[7] && s[7] != '/') ||
            (!strncmp(s, "https://", 8) && s[8] && s[8] != '/'));
}
bool muse_tts_busy(void)
{
    return outstanding != 0;
}
bool muse_tts_current(uint32_t value)
{
    return value == epoch;
}
void muse_tts_cancel(void)
{
    if (!config_lock)
        return;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    speech_t *discard[4];
    unsigned count = 0;
    taskENTER_CRITICAL();
    if (++epoch == 0)
        epoch++;
    taskEXIT_CRITICAL();
    while (queue && count < 4 && xQueueReceive(queue, &discard[count], 0) == pdTRUE)
        count++;
    taskENTER_CRITICAL();
    outstanding -= count;
    taskEXIT_CRITICAL();
    xSemaphoreGive(config_lock);
    for (unsigned i = 0; i < count; i++) {
        memset(discard[i], 0, sizeof(*discard[i]));
        free(discard[i]);
    }
}
bool muse_tts_enqueue(const char *text, bool automatic)
{
    return muse_tts_enqueue_display(text, automatic, 0);
}
bool muse_tts_enqueue_display(const char *text, bool automatic, uint32_t scene)
{
    if (!worker_task || !queue || !config_lock || !text || !*text || strlen(text) > 2048 ||
        xSemaphoreTake(config_lock, 0) != pdTRUE)
        return false;
    if (!*config.url || (automatic && !config.automatic)) {
        xSemaphoreGive(config_lock);
        return false;
    }
    speech_t *job = kmalloc(sizeof(*job), MM_FLAG_HEAP_PSRAM_0);
    if (!job) {
        xSemaphoreGive(config_lock);
        return false;
    }
    strcpy(job->text, text);
    job->scene = scene;
    job->page_count = muse_display_reply_breaks(scene, text, job->ends);
    taskENTER_CRITICAL();
    job->epoch = epoch;
    outstanding++;
    taskEXIT_CRITICAL();
    if (xQueueSend(queue, &job, 0) != pdTRUE) {
        taskENTER_CRITICAL();
        outstanding--;
        taskEXIT_CRITICAL();
        memset(job, 0, sizeof(*job));
        free(job);
        xSemaphoreGive(config_lock);
        return false;
    }
    xSemaphoreGive(config_lock);
    printf("MUSE TTS_QUEUED bytes=%u automatic=%u\r\n", (unsigned)strlen(text),
           automatic ? 1U : 0U);
    return true;
}
void muse_tts_playback_done(uint32_t value, const char *error, uint32_t samples)
{
    if (value != active_epoch)
        return;
    playback_error = error;
    chunk_played = samples;
    if (worker_task)
        xTaskNotifyGive(worker_task);
}
cJSON *muse_tts_status(void)
{
    cJSON *r = cJSON_CreateObject();
    if (!r)
        return NULL;
    cJSON_AddBoolToObject(r, "configured", *config.url != 0);
    cJSON_AddBoolToObject(r, "automatic", config.automatic);
    cJSON_AddBoolToObject(r, "busy", muse_tts_busy());
    cJSON_AddStringToObject(r, "phase", phase);
    cJSON_AddStringToObject(r, "last_error", last_error);
    cJSON_AddNumberToObject(r, "queued", queue ? uxQueueMessagesWaiting(queue) : 0);
    cJSON_AddNumberToObject(r, "played_samples", played);
    cJSON_AddNumberToObject(r, "segments_played", segments_played);
    cJSON_AddNumberToObject(r, "first_audio_ms", first_audio_ms);
    cJSON_AddNumberToObject(r, "completed", completed);
    cJSON_AddNumberToObject(r, "failed", failed);
    return r;
}
cJSON *muse_tts_configure(cJSON *params)
{
    if (!config_lock || xSemaphoreTake(config_lock, 0) != pdTRUE)
        return NULL;
    if (muse_tts_busy()) {
        xSemaphoreGive(config_lock);
        return NULL;
    }
    config_t next = config;
    cJSON *url = cJSON_GetObjectItemCaseSensitive(params, "url"),
          *automatic = cJSON_GetObjectItemCaseSensitive(params, "automatic");
    if ((url && (!cJSON_IsString(url) || (*url->valuestring && !valid_url(url->valuestring)))) ||
        (automatic && !cJSON_IsBool(automatic))) {
        xSemaphoreGive(config_lock);
        return NULL;
    }
    if (url)
        strcpy(next.url, url->valuestring);
    if (automatic)
        next.automatic = cJSON_IsTrue(automatic);
    next.magic = TTS_MAGIC;
    if (lfs_kv_set_blob("muse_tts_v1", &next, sizeof(next)) != LFS_KV_OK) {
        xSemaphoreGive(config_lock);
        return NULL;
    }
    taskENTER_CRITICAL();
    config = next;
    taskEXIT_CRITICAL();
    xSemaphoreGive(config_lock);
    return muse_tts_status();
}
/* Fetch one complete WAV while the previous one plays on the audio worker.
 * Legacy services may omit next_url and still deliver a single complete WAV. */
static const char *fetch_segment(const char *endpoint, const char *body, uint32_t value,
                                 uint8_t **data, size_t *length, char next[384], unsigned *page)
{
    char *response = NULL;
    cJSON *reply = NULL;
    int status = 0;
    const char *error = NULL;
    *data = NULL;
    *length = 0;
    next[0] = 0;
    *page = 0;
    if (muse_post_json(endpoint, body, &response, &status, value) || status != 200)
        error = "tts_service_failed";
    else if (!muse_json_depth_valid(response) || !(reply = cJSON_Parse(response)))
        error = "tts_response_invalid";
    if (!error && !muse_tts_current(value))
        error = "cancelled";
    if (!error) {
        cJSON *number = cJSON_GetObjectItemCaseSensitive(reply, "page");
        if (number && (!cJSON_IsNumber(number) || number->valuedouble != number->valueint ||
                       number->valueint < 0 || number->valueint >= MUSE_DISPLAY_MAX_PAGES))
            error = "tts_page_invalid";
        else if (number)
            *page = number->valueint;
        cJSON *url = cJSON_GetObjectItemCaseSensitive(reply, "audio_url");
        cJSON *continuation = cJSON_GetObjectItemCaseSensitive(reply, "next_url");
        if (!cJSON_IsString(url) || !url->valuestring || strlen(url->valuestring) > 2047 ||
            strpbrk(url->valuestring, "\r\n") ||
            (strncmp(url->valuestring, "http://", 7) && strncmp(url->valuestring, "https://", 8)))
            error = "tts_response_invalid";
        else if (continuation &&
                 (!cJSON_IsString(continuation) || !valid_url(continuation->valuestring)))
            error = "tts_response_invalid";
        else if (!error) {
            if (continuation)
                strcpy(next, continuation->valuestring);
            if (muse_download_tts_audio(url->valuestring, data, length, value))
                error = "tts_download_failed";
        }
    }
    if (response) {
        memset(response, 0, strlen(response));
        free(response);
    }
    cJSON_Delete(reply);
    if (!muse_tts_current(value))
        error = "cancelled";
    if (error) {
        free(*data);
        *data = NULL;
        *length = 0;
    }
    return error;
}
static void worker(void *unused)
{
    (void)unused;
    for (;;) {
        speech_t *job;
        if (xQueueReceive(queue, &job, portMAX_DELAY) != pdTRUE)
            continue;
        if (!muse_tts_current(job->epoch)) {
            memset(job, 0, sizeof(*job));
            free(job);
            taskENTER_CRITICAL();
            outstanding--;
            taskEXIT_CRITICAL();
            continue;
        }
        xSemaphoreTake(config_lock, portMAX_DELAY);
        char endpoint[384];
        strcpy(endpoint, config.url);
        xSemaphoreGive(config_lock);
        active_epoch = job->epoch;
        phase = "synthesizing";
        last_error = "";
        played = segments_played = first_audio_ms = 0;
        int64_t began = esp_timer_get_time();
        const char *error = NULL;
        uint8_t *data = NULL;
        size_t length = 0;
        char *body = NULL;
        cJSON *request = cJSON_CreateObject();
        if (request && job->page_count > 1) {
            cJSON *breaks = cJSON_AddArrayToObject(request, "page_breaks");
            bool valid = breaks != NULL;
            for (unsigned i = 0; valid && i + 1 < job->page_count; i++)
                valid = cJSON_AddItemToArray(breaks, cJSON_CreateNumber(job->ends[i]));
            if (!valid) {
                cJSON_Delete(request);
                request = NULL;
            }
        }
        if (request && cJSON_AddStringToObject(request, "text", job->text) &&
            cJSON_AddNumberToObject(request, "sample_rate", 8000) &&
            cJSON_AddBoolToObject(request, "segmented", true))
            body = cJSON_PrintUnformatted(request);
        cJSON_Delete(request);
        char next[384];
        unsigned page = 0;
        if (!body)
            error = "out_of_memory";
        else
            error = fetch_segment(endpoint, body, job->epoch, &data, &length, next, &page);
        if (body) {
            memset(body, 0, strlen(body));
            free(body);
        }
        while (!error && data) {
            if (segments_played >= 64) {
                error = "tts_segment_limit";
                break;
            }
            phase = "waiting_audio";
            int64_t deadline = esp_timer_get_time() + 5000000;
            while (muse_audio_busy() && muse_tts_current(job->epoch) &&
                   esp_timer_get_time() < deadline)
                vTaskDelay(pdMS_TO_TICKS(20));
            if (!muse_tts_current(job->epoch)) {
                error = "cancelled";
                break;
            }
            if (job->page_count && page >= job->page_count) {
                error = "tts_page_invalid";
                break;
            }
            muse_display_reply_page(job->scene, page);
            ulTaskNotifyTake(pdTRUE, 0);
            playback_error = NULL;
            chunk_played = 0;
            if (!muse_audio_play_owned(data, length, job->epoch)) {
                error = "audio_busy";
                break;
            }
            data = NULL;
            phase = "speaking";
            if (!first_audio_ms)
                first_audio_ms = (uint32_t)((esp_timer_get_time() - began) / 1000);
            printf("MUSE TTS_SEGMENT_STARTED index=%u first_audio_ms=%u\r\n",
                   (unsigned)segments_played + 1, (unsigned)first_audio_ms);
            /* At most one prefetched WAV, without creating another task or
             * queue. Notifications retain completion while HTTP is active. */
            const char *next_error = NULL;
            unsigned prefetched_page = 0;
            if (*next) {
                strcpy(endpoint, next);
                printf("MUSE TTS_PREFETCH index=%u\r\n", (unsigned)segments_played + 2);
                next_error = fetch_segment(endpoint, "{}", job->epoch, &data, &length, next,
                                           &prefetched_page);
            }
            if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(130000)))
                error = "playback_timeout";
            else {
                played += chunk_played;
                error = playback_error;
                if (!error)
                    segments_played++;
            }
            if (!error)
                error = next_error;
            page = prefetched_page;
        }
        free(data);
        if (!muse_tts_current(job->epoch))
            error = "cancelled";
        if (error) {
            last_error = error;
            phase = !strcmp(error, "cancelled") ? "cancelled" : "failed";
            if (strcmp(error, "cancelled"))
                failed++;
        } else {
            completed++;
            phase = "complete";
        }
        printf("MUSE TTS_DONE ok=%u samples=%u error=%s\r\n", error ? 0U : 1U, (unsigned)played,
               error ? error : "none");
        memset(job, 0, sizeof(*job));
        free(job);
        taskENTER_CRITICAL();
        outstanding--;
        taskEXIT_CRITICAL();
    }
}

void muse_tts_init(void)
{
    size_t size = 0, read = lfs_kv_get_blob("muse_tts_v1", &config, sizeof(config), &size);
    if (read != sizeof(config) || size != sizeof(config) || config.magic != TTS_MAGIC ||
        !memchr(config.url, 0, sizeof(config.url)) || (*config.url && !valid_url(config.url))) {
        memset(&config, 0, sizeof(config));
        config.magic = TTS_MAGIC;
        config.automatic = true;
        snprintf(config.url, sizeof(config.url), "%s", MUSE_TTS_URL);
    }
    queue = xQueueCreate(4, sizeof(speech_t *));
    if (!queue)
        return;
    config_lock = xSemaphoreCreateMutex();
    if (!config_lock)
        return;
    worker_task = xTaskCreateStatic(worker, "muse_tts", 8192, NULL, 3, stack, &tcb);
    printf("MUSE TTS_READY configured=%u automatic=%u\r\n", *config.url ? 1U : 0U,
           config.automatic ? 1U : 0U);
}
