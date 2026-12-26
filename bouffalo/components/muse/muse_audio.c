#include "muse_board.h"
#include "muse_audio.h"
#include "muse_platform.h"
#include "muse_display.h"
#include "muse_tts.h"
#include "muse_input.h"
#include "muse_resample.h"
#include "private_config.h"
#include "muse_wave_player.h"
#include "minimp3.h"
#include "task.h"
#include "queue.h"
#include "mm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 8000U
#define MAX_SAMPLES (RATE * 15)
#define PSRAM __attribute__((section(".psram_noinit"), aligned(64)))
static int16_t recording[MAX_SAMPLES] PSRAM;
static int16_t reference[RATE * 2] PSRAM;
static int16_t speaker_echo[RATE * 2] PSRAM;
static volatile uint32_t echo_samples, echo_peak;
static volatile uint32_t reference_samples, reference_peak, reference_rms;
static volatile bool reference_active;
static StackType_t worker_stack[8192] PSRAM;
static StaticTask_t worker_tcb;
static QueueHandle_t jobs;
static volatile bool ready, busy, capturing, playing, cancel_job, end_record;
static volatile bool voice_capture_job;
static volatile uint32_t samples_recorded, record_limit, capture_frames, peak, rms, played_samples;
static volatile uint32_t recording_starts;
static uint32_t recorded_peak, recorded_rms;
static unsigned replay_gain = 1;
static const char *last_error = "", *operation = "idle";
static unsigned volume = 70;
static volatile unsigned io_rate = RATE;
static unsigned io_channels = 1, source_rate_last = RATE, source_channels_last = 1;
static unsigned reference_rate = RATE, echo_rate = RATE;
static muse_resample3_t playback_resampler;
static bool resample_playback;
static int64_t playback_started;
/* Lock the DAC to the PCM bus. MCLK playback produced audible distortion on
 * BL618DG/JY6316; changing only to BCLK removed the measured sidebands. */
static bool speaker_output = true, dac_bclk = true, dsp_bypass = true, post_dac_feedback;
/* Keep the idle I2S clocks running during codec setup. On the validated new
 * BL618DG board, deferred prepare() completed playback without a DAC signal;
 * config() restored both the post-DAC digital loopback tone and speaker sound.
 * Retain prepare() as an explicit UART diagnostic option. */
static bool slot_scan, i2s_reset = true, sdk_prepare = false;
static unsigned muse_audio_mic_source = WAVE_PLAYER_REC_MONO_SOURCE,
                muse_audio_ref_source = WAVE_PLAYER_REC_LOOPBACK_SOURCE;
static struct {
    uint32_t samples, peak;
    uint64_t energy;
} slot_stats[4];
static const char *feed_error;
typedef struct {
    char url[2048], id[128];
    unsigned kind, seconds;
    uint32_t session, voice_session, tts_epoch;
    uint8_t *data;
    size_t length;
    bool send;
} audio_job_t;
enum { RECORD = 1, PLAY_URL, PLAY_OWNED };

static audio_job_t *allocate_job(void)
{
    /* URL/request storage is not DMA memory. Keep this >2 KiB object out of
     * OCRAM, where the player must allocate its task stack after download. */
    audio_job_t *job = kmalloc(sizeof(*job), MM_FLAG_HEAP_PSRAM_0);
    if (job)
        memset(job, 0, sizeof(*job));
    return job;
}

static cJSON *failure(const char *code, const char *message)
{
    cJSON *r = cJSON_CreateObject(), *e = cJSON_CreateObject();
    if (!r || !e) {
        cJSON_Delete(r);
        cJSON_Delete(e);
        return NULL;
    }
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(e, "code", code);
    cJSON_AddStringToObject(e, "message", message);
    cJSON_AddItemToObject(r, "error", e);
    return r;
}
static uint32_t isqrt(uint64_t n)
{
    uint64_t bit = UINT64_C(1) << 62, result = 0;
    while (bit > n)
        bit >>= 2;
    while (bit) {
        if (n >= result + bit) {
            n -= result + bit;
            result = (result >> 1) + bit;
        } else
            result >>= 1;
        bit >>= 2;
    }
    return result;
}
static void captured(const int16_t *pcm, uint32_t count, uint32_t rate, void *unused)
{
    (void)unused;
    if (rate != io_rate || !pcm || !count)
        return;
    uint32_t p = 0;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < count; i++) {
        int32_t v = pcm[i];
        uint32_t a = v < 0 ? -v : v;
        if (a > p)
            p = a;
        sum += (uint64_t)a * a;
    }
    taskENTER_CRITICAL();
    capture_frames++;
    peak = p;
    rms = isqrt(sum / count);
    if (reference_active) {
        uint32_t n = count;
        if (n > RATE * 2 - echo_samples)
            n = RATE * 2 - echo_samples;
        if (n) {
            memcpy(speaker_echo + echo_samples, pcm, n * 2);
            echo_samples += n;
            if (p > echo_peak)
                echo_peak = p;
        }
    }
    if (capturing && rate == RATE) {
        uint32_t n = count;
        if (n > record_limit - samples_recorded)
            n = record_limit - samples_recorded;
        memcpy(recording + samples_recorded, pcm, n * 2);
        samples_recorded += n;
    }
    taskEXIT_CRITICAL();
}
static void referenced(const int16_t *pcm, uint32_t count, uint32_t rate, void *unused)
{
    (void)unused;
    if (!reference_active || rate != io_rate || !count)
        return;
    uint32_t p = 0;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < count; i++) {
        int32_t v = pcm[i];
        uint32_t a = v < 0 ? -v : v;
        if (a > p)
            p = a;
        sum += (uint64_t)a * a;
    }
    taskENTER_CRITICAL();
    unsigned slot = muse_audio_ref_source;
    if (slot < 4) {
        slot_stats[slot].samples += count;
        slot_stats[slot].energy += sum;
        if (p > slot_stats[slot].peak)
            slot_stats[slot].peak = p;
    }
    if (p > reference_peak)
        reference_peak = p;
    reference_rms = isqrt(sum / count);
    uint32_t n = count;
    if (n > RATE * 2 - reference_samples)
        n = RATE * 2 - reference_samples;
    if (n) {
        memcpy(reference + reference_samples, pcm, n * 2);
        reference_samples += n;
    }
    if (slot_scan) {
        muse_audio_ref_source = (slot + 1) % 4;
        wave_player_rec_set_loopback_source(muse_audio_ref_source);
    }
    taskEXIT_CRITICAL();
}
static uint16_t le16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t le32(const uint8_t *p)
{
    return le16(p) | ((uint32_t)le16(p + 2) << 16);
}
static bool current(const audio_job_t *j)
{
    return !cancel_job && (!j->session || muse_noise_session_current(j->session)) &&
           (!j->tts_epoch || muse_tts_current(j->tts_epoch));
}
static bool supported_rate(unsigned rate)
{
    switch (rate) {
    case 8000:
    case 11025:
    case 12000:
    case 16000:
    case 22050:
    case 24000:
    case 32000:
    case 44100:
    case 48000:
        return true;
    default:
        return false;
    }
}
static bool start_io(bool speaker, unsigned rate, unsigned channels)
{
    const muse_audio_hw_config_t config = {.reset_i2s = i2s_reset,
                                           .prepare = sdk_prepare,
                                           .bclk = dac_bclk,
                                           .raw_dac = dsp_bypass,
                                           .feedback = post_dac_feedback,
                                           .speaker = speaker_output,
                                           .volume = volume};
    io_rate = rate;
    io_channels = 1;
    source_channels_last = channels;
    source_rate_last = rate;
    if (speaker) {
        reference_rate = echo_rate = rate;
    }
    if (!muse_board_audio_start(speaker, rate, channels, &config))
        return false;
    if (speaker)
        playback_started = esp_timer_get_time();
    return true;
}
static bool start_pcm_io(unsigned rate, unsigned channels)
{
    unsigned output_rate = muse_board_pcm_playback_rate(rate);
    if (output_rate != rate && !(rate == 8000U && output_rate == 24000U))
        return false;
    resample_playback = output_rate != rate;
    muse_resample3_reset(&playback_resampler);
    bool ok = start_io(true, output_rate, channels);
    source_rate_last = rate;
    return ok;
}
static bool feed(const audio_job_t *j, const int16_t *pcm, size_t n)
{
    const uint8_t *data = (const uint8_t *)pcm;
    size_t used = 0, total = n * io_channels * 2;
    int64_t deadline = esp_timer_get_time() + 2000000;
    while (used < total) {
        if (!current(j))
            return false;
        int bytes = wave_player_feed((uint8_t *)data + used, total - used);
        if (bytes < 0 || (size_t)bytes > total - used || bytes % (io_channels * 2)) {
            feed_error = "playback_error";
            return false;
        }
        if (bytes) {
            used += bytes;
            played_samples += bytes / (io_channels * 2);
            deadline = esp_timer_get_time() + 2000000;
        } else {
            if (esp_timer_get_time() > deadline) {
                feed_error = "playback_stalled";
                return false;
            }
            /* Refill promptly, preserving margin for decode/network jitter. */
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
    return true;
}
static void recorded_stats(void)
{
    uint32_t p = 0;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < samples_recorded; i++) {
        int32_t v = recording[i];
        uint32_t a = v < 0 ? -v : v;
        if (a > p)
            p = a;
        sum += (uint64_t)a * a;
    }
    recorded_peak = p;
    recorded_rms = samples_recorded ? isqrt(sum / samples_recorded) : 0;
}
static bool play_pcm(const audio_job_t *j, const uint8_t *data, size_t frames, unsigned channels,
                     unsigned gain)
{
    /* JY6311 has one receive mixer feeding the DAC; its reset profile selects
     * RxL only. Mix stereo in 32-bit arithmetic so RxR content is retained,
     * then send mono at the original rate without sample-rate conversion. */
    int16_t out[160], interpolated[480];
    for (size_t at = 0; at < frames;) {
        size_t n = frames - at;
        if (n > 160)
            n = 160;
        for (size_t i = 0; i < n; i++) {
            int32_t v = (int16_t)le16(data + (at + i) * channels * 2);
            if (channels == 2)
                v = (v + (int16_t)le16(data + (at + i) * 4 + 2)) / 2;
            if (gain > 1)
                v *= gain;
            if (v > 32767)
                v = 32767;
            else if (v < -32768)
                v = -32768;
            out[i] = (int16_t)v;
        }
        if (resample_playback)
            muse_resample3_process(&playback_resampler, out, n, interpolated);
        if (!feed(j, resample_playback ? interpolated : out, resample_playback ? n * 3 : n))
            return false;
        at += n;
    }
    return true;
}
static const char *play_wav(const audio_job_t *j, const uint8_t *data, size_t length,
                            unsigned *rate)
{
    if (length < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
        return "invalid_audio";
    unsigned channels = 0, bits = 0, encoding = 0;
    const uint8_t *pcm = NULL;
    size_t bytes = 0;
    for (size_t off = 12; off + 8 <= length;) {
        uint32_t size = le32(data + off + 4);
        if (size > length - off - 8)
            return "invalid_audio";
        if (!memcmp(data + off, "fmt ", 4) && size >= 16) {
            encoding = le16(data + off + 8);
            channels = le16(data + off + 10);
            *rate = le32(data + off + 12);
            bits = le16(data + off + 22);
            if (le16(data + off + 20) != channels * 2)
                return "invalid_audio";
        }
        if (!memcmp(data + off, "data", 4)) {
            pcm = data + off + 8;
            bytes = size;
        }
        off += 8 + (size_t)size + (size & 1);
    }
    if (!pcm || !bytes || encoding != 1 || bits != 16 || (channels != 1 && channels != 2) ||
        !supported_rate(*rate) || bytes % (channels * 2))
        return "invalid_audio";
    if (bytes / (channels * 2) > (size_t)*rate * 120)
        return "audio_too_long";
    printf("MUSE AUDIO_DECODE format=pcm16_wav rate=%u channels=%u bytes=%u\r\n", *rate, channels,
           (unsigned)bytes);
    if (!start_pcm_io(*rate, channels))
        return "dac_clock_error";
    playing = true;
    return play_pcm(j, pcm, bytes / (channels * 2), channels, 1) ? NULL : "cancelled";
}
static const char *play_mp3(const audio_job_t *j, const uint8_t *data, size_t length,
                            unsigned *rate)
{
    mp3dec_t *decoder = kmalloc(sizeof(*decoder), MM_FLAG_HEAP_PSRAM_0);
    int16_t *pcm = kmalloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2, MM_FLAG_HEAP_PSRAM_0);
    if (!decoder || !pcm) {
        free(decoder);
        free(pcm);
        return "out_of_memory";
    }
    mp3dec_init(decoder);
    size_t off = 0;
    bool decoded = false;
    const char *error = NULL;
    unsigned channels = 0;
    while (off < length && current(j)) {
        mp3dec_frame_info_t info;
        int n = mp3dec_decode_frame(decoder, data + off, length - off, pcm, &info);
        if (info.frame_bytes <= 0)
            break;
        off += info.frame_bytes;
        if (!n)
            continue;
        if ((info.channels != 1 && info.channels != 2) || !supported_rate(info.hz) ||
            (decoded && (*rate != (unsigned)info.hz || channels != (unsigned)info.channels))) {
            error = "invalid_audio";
            break;
        }
        if (!decoded) {
            printf("MUSE AUDIO_DECODE format=mp3 rate=%d channels=%d bytes=%u\r\n", info.hz,
                   info.channels, (unsigned)length);
            *rate = info.hz;
            channels = info.channels;
            if (!start_pcm_io(*rate, channels)) {
                error = "dac_clock_error";
                break;
            }
            playing = true;
        }
        decoded = true;
        if (!play_pcm(j, (const uint8_t *)pcm, n, info.channels, 1)) {
            error = "cancelled";
            break;
        }
        if (played_samples > io_rate * 120) {
            error = "audio_too_long";
            break;
        }
    }
    if (!current(j))
        error = "cancelled";
    else if (!decoded && !error)
        error = "invalid_audio";
    free(decoder);
    free(pcm);
    return error;
}
static bool queue_pcm_note(const int16_t *pcm, uint32_t count, uint32_t session,
                           uint32_t display_scene)
{
    if (!pcm || count < RATE * 3 / 10 || count > MAX_SAMPLES)
        return false;
    size_t bytes = count * sizeof(*pcm);
    int16_t *snapshot = kmalloc(bytes, MM_FLAG_HEAP_PSRAM_0);
    if (!snapshot)
        return false;
    memcpy(snapshot, pcm, bytes);
    if (!muse_voice_submit_pcm(snapshot, count, session, display_scene)) {
        memset(snapshot, 0, bytes);
        free(snapshot);
        return false;
    }
    return true;
}
static bool queue_note(const audio_job_t *j, uint32_t display_scene)
{
    return queue_pcm_note(recording, samples_recorded, j->voice_session, display_scene);
}
static void worker(void *unused)
{
    (void)unused;
    while (!muse_wifi_ready)
        vTaskDelay(pdMS_TO_TICKS(100));
    if (muse_board_audio_init() || muse_wave_player_rec_set_callback(captured, NULL) ||
        wave_player_rec_loopback_set_callback(referenced, NULL) ||
        wave_player_set_mic_volume(100) || wave_player_set_volume(volume)) {
        last_error = "codec_init_failed";
        printf("MUSE AUDIO_INIT_FAILED\r\n");
        vTaskDelete(NULL);
        return;
    }
    wave_loopback_enable(true);
    ready = true;
    printf("MUSE AUDIO_READY codec=%s rate=%u mic_slot=%u pa_gpio=%d aec=0\r\n",
           muse_board_codec_name(), RATE, muse_audio_mic_source, muse_board_speaker_gpio());
    for (;;) {
        audio_job_t *j = NULL;
        if (xQueueReceive(jobs, &j, portMAX_DELAY) != pdTRUE)
            continue;
        const char *error = NULL;
        uint8_t *data = j->data;
        size_t length = j->length;
        unsigned source_rate = RATE;
        bool note_sent = false;
        uint32_t caption_scene = 0;
        int64_t start = esp_timer_get_time();
        played_samples = 0;
        playback_started = 0;
        feed_error = NULL;
        bool local_skill = j->kind == PLAY_OWNED;
        if (local_skill) {
            /* Use the speaker route while retaining the selected volume and
             * DAC clock, including the board's BCLK playback default. */
            speaker_output = true;
            post_dac_feedback = false;
            dsp_bypass = true;
            /* Board startup selects the clock after stopping DMA. Changing
             * a live ES8388 MCLK here resets its capture filter state. */
            printf("MUSE AUDIO_LOCAL_SKILL name=tts sample=speech output=speaker volume=%u\r\n",
                   volume);
        }
        printf("MUSE AUDIO_JOB_STARTED kind=%u seconds=%u remote=%u output=%s volume=%u\r\n",
               j->kind, j->seconds, j->session ? 1U : 0U, speaker_output ? "speaker" : "headphone",
               volume);
        if (!current(j))
            error = "cancelled";
        else if (j->kind == RECORD) {
            operation = "preparing_recording";
            caption_scene = muse_display_audio_caption_timed("Preparing recording...", 0, 0, true,
                                                             MUSE_AUDIO_TIMER_OFF);
            bool io_ready = start_io(false, RATE, 1);
            int64_t prepare = esp_timer_get_time() + 100000;
            while (io_ready && current(j) && esp_timer_get_time() < prepare)
                vTaskDelay(pdMS_TO_TICKS(20));
            recorded_peak = recorded_rms = 0;
            replay_gain = 1;
            taskENTER_CRITICAL();
            samples_recorded = 0;
            record_limit = j->seconds * RATE;
            capturing = io_ready && current(j);
            if (capturing)
                recording_starts++;
            taskEXIT_CRITICAL();
            operation = "recording";
            if (capturing && caption_scene)
                caption_scene =
                    muse_display_audio_caption_timed("Recording; please speak...", caption_scene, 0,
                                                     false, MUSE_AUDIO_TIMER_RECORDING);
            int64_t deadline = esp_timer_get_time() + (j->seconds + 2) * 1000000LL;
            while (io_ready && samples_recorded < record_limit && !end_record && current(j) &&
                   esp_timer_get_time() < deadline)
                vTaskDelay(pdMS_TO_TICKS(10));
            capturing = false;
            wave_player_stop();
            recorded_stats();
            if (!io_ready)
                error = "adc_init_failed";
            else if (!current(j))
                error = "cancelled";
            else if (!samples_recorded || (!end_record && samples_recorded < record_limit))
                error = "capture_timeout";
            if (!error && j->send) {
                if (caption_scene)
                    caption_scene = muse_display_audio_caption(
                        "Recording complete; waiting for Muse...", caption_scene, 0, false);
                if (!(note_sent = queue_note(j, caption_scene)))
                    error = "voice_upload_unavailable";
            }
            printf("MUSE AUDIO_RECORDED samples=%u rate=8000\r\n", (unsigned)samples_recorded);
        }
        if (!error && j->kind != RECORD) {
            bool download = j->kind == PLAY_URL;
            caption_scene = muse_display_audio_caption(
                download ? "Downloading audio..." : "Speaking reply...", caption_scene, 0, false);
            operation = download ? "downloading" : "playing";
            if (download) {
                int rc = muse_download_audio(j->url, &data, &length);
                if (rc)
                    error = "download_failed";
            }
            if (!error && current(j)) {
                reference_samples = reference_peak = reference_rms = 0;
                echo_samples = echo_peak = 0;
                reference_active = true;
                operation = "playing";
                int64_t began = esp_timer_get_time();
                if (caption_scene && download)
                    caption_scene =
                        muse_display_audio_caption("Playing audio...", caption_scene, 0, false);
                error = length >= 12 && !memcmp(data, "RIFF", 4)
                            ? play_wav(j, data, length, &source_rate)
                            : play_mp3(j, data, length, &source_rate);
                if (feed_error)
                    error = feed_error;
                unsigned frames = io_rate == RATE ? 160 : io_rate / 25;
                int64_t drain = (int64_t)frames * 3000000 / io_rate + 50000;
                if (drain < 100000)
                    drain = 100000;
                int64_t done = (playback_started ? playback_started : began) +
                               (int64_t)played_samples * 1000000 / io_rate + drain;
                while (!error && current(j) && esp_timer_get_time() < done)
                    vTaskDelay(pdMS_TO_TICKS(10));
                capturing = false;
                playing = false;
                reference_active = false;
                wave_player_stop();
                printf("MUSE AUDIO_DAC_REFERENCE samples=%u peak=%u rms=%u\r\n",
                       (unsigned)reference_samples, (unsigned)reference_peak,
                       (unsigned)reference_rms);
                if (!current(j))
                    error = "cancelled";
            } else if (!error)
                error = "cancelled";
        }
        free(data);
        last_error = error ? error : "";
        operation = "idle";
        capturing = playing = false;
        voice_capture_job = false;
        busy = false;
        if (caption_scene && !note_sent) {
            const char *message = error ? (!strcmp(error, "cancelled") ? "Operation stopped"
                                                                       : "Audio operation failed")
                                        : "Playback complete";
            muse_display_audio_caption(message, caption_scene, 2000, false);
        }
        cJSON *r = error ? failure(error, "Audio operation failed; query audio.status for details")
                         : cJSON_CreateObject();
        if (r && !error) {
            cJSON_AddBoolToObject(r, "ok", true);
            cJSON *p = muse_audio_status();
            cJSON_AddItemToObject(r, "payload", p);
            cJSON_AddBoolToObject(p, "voice_note_queued", note_sent);
            cJSON_AddNumberToObject(p, "source_sample_rate", source_rate);
            cJSON_AddNumberToObject(p, "ms", (esp_timer_get_time() - start) / 1000);
            if (local_skill) {
                cJSON_AddStringToObject(p, "local_skill", "tts");
                cJSON_AddStringToObject(p, "sample", "speech");
            }
        }
        printf("MUSE AUDIO_JOB_DONE ok=%d played_samples=%u error=%s\r\n", !error,
               (unsigned)played_samples, error ? error : "none");
        if (j->tts_epoch)
            muse_tts_playback_done(j->tts_epoch, error, played_samples);
        if (j->session)
            muse_noise_queue_result(j->session, j->id, r);
        else
            cJSON_Delete(r);
        memset(j, 0, sizeof(*j));
        free(j);
    }
}
void muse_audio_init(void)
{
    jobs = xQueueCreate(1, sizeof(audio_job_t *));
    if (!jobs)
        return;
    xTaskCreateStatic(worker, "muse_audio", 8192, NULL, 4, worker_stack, &worker_tcb);
}
cJSON *muse_audio_status(void)
{
    cJSON *r = cJSON_CreateObject();
    if (!r)
        return NULL;
    cJSON_AddBoolToObject(r, "ready", ready);
    cJSON_AddBoolToObject(r, "busy", busy);
    cJSON_AddStringToObject(r, "codec", muse_board_codec_name());
    cJSON_AddStringToObject(r, "operation", operation);
    cJSON_AddStringToObject(r, "last_error", last_error);
    cJSON_AddNumberToObject(r, "sample_rate", io_rate);
    cJSON_AddNumberToObject(r, "recording_sample_rate", RATE);
    cJSON_AddNumberToObject(r, "source_sample_rate", source_rate_last);
    cJSON_AddNumberToObject(r, "source_channels", source_channels_last);
    cJSON_AddNumberToObject(r, "output_channels", 1);
    cJSON_AddStringToObject(r, "stereo_mix", "average_left_right");
    cJSON_AddNumberToObject(r, "mic_slot", muse_audio_mic_source);
    cJSON_AddNumberToObject(r, "volume", volume);
    cJSON_AddNumberToObject(r, "reference_slot", muse_audio_ref_source);
    cJSON_AddBoolToObject(r, "slot_scan", slot_scan);
    cJSON_AddNumberToObject(r, "pa_gpio", muse_board_speaker_gpio());
    cJSON_AddBoolToObject(r, "pa_enabled", ready && muse_board_speaker_enabled());
    cJSON_AddNumberToObject(r, "recorded_peak", recorded_peak);
    cJSON_AddNumberToObject(r, "recorded_rms", recorded_rms);
    cJSON_AddNumberToObject(r, "replay_gain", replay_gain);
    cJSON_AddStringToObject(r, "output", speaker_output ? "speaker" : "headphone");
    cJSON_AddStringToObject(r, "dac_clock_source", muse_board_audio_clock_source(dac_bclk));
    cJSON_AddBoolToObject(r, "dac_dsp_bypass", dsp_bypass);
    cJSON_AddBoolToObject(r, "post_dac_feedback", post_dac_feedback);
    cJSON_AddBoolToObject(r, "i2s_reset_before_start", i2s_reset);
    cJSON_AddBoolToObject(r, "sdk_playback_prepare", sdk_prepare);
    cJSON_AddNumberToObject(r, "i2s_ref_clock_hz", muse_board_audio_reference_hz());
    cJSON_AddNumberToObject(r, "dac_reference_samples", reference_samples);
    cJSON_AddNumberToObject(r, "dac_reference_peak", reference_peak);
    cJSON_AddNumberToObject(r, "dac_reference_rms", reference_rms);
    cJSON_AddNumberToObject(r, "dac_reference_rate", reference_rate);
    cJSON_AddNumberToObject(r, "speaker_echo_samples", echo_samples);
    cJSON_AddNumberToObject(r, "speaker_echo_peak", echo_peak);
    cJSON_AddNumberToObject(r, "speaker_echo_rate", echo_rate);
    cJSON_AddBoolToObject(r, "recording", capturing);
    cJSON_AddBoolToObject(r, "playing", playing);
    cJSON_AddBoolToObject(r, "aec", false);
    cJSON_AddBoolToObject(r, "wake_word", false);
    cJSON_AddNumberToObject(r, "recording_starts", recording_starts);
    cJSON_AddNumberToObject(r, "recorded_ms", muse_audio_recorded_ms());
    taskENTER_CRITICAL();
    uint32_t f = capture_frames, p = peak, v = rms, n = samples_recorded, played = played_samples;
    taskEXIT_CRITICAL();
    cJSON_AddNumberToObject(r, "capture_frames", f);
    cJSON_AddNumberToObject(r, "peak", p);
    cJSON_AddNumberToObject(r, "rms", v);
    cJSON_AddNumberToObject(r, "recorded_samples", n);
    cJSON_AddNumberToObject(r, "played_samples", played);
    return r;
}
cJSON *muse_audio_command(const char *command, cJSON *params, const char *id, uint32_t session)
{
    if (!strcmp(command, "voice.status")) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "ok", true);
        cJSON_AddItemToObject(r, "payload", muse_voice_status());
        return r;
    }
    if (!strcmp(command, "voice.start") || !strcmp(command, "voice.end")) {
        muse_input_simulate(!strcmp(command, "voice.start"));
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "ok", true);
        cJSON_AddItemToObject(r, "payload", muse_input_status());
        return r;
    }
#ifdef CONFIG_MUSE_LOCAL_TTS
    if (!strcmp(command, "voice.say")) {
        cJSON *text = cJSON_GetObjectItemCaseSensitive(params, "text");
        if (!cJSON_IsString(text) || !text->valuestring || !*text->valuestring ||
            strlen(text->valuestring) > 2048)
            return failure("invalid_params", "Text must contain 1-2048 UTF-8 bytes");
        if (!muse_tts_enqueue(text->valuestring, false))
            return failure("tts_unavailable", "Configure TTS or wait for queue space");
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "ok", true);
        cJSON_AddItemToObject(r, "payload", muse_tts_status());
        return r;
    }
    if (!strcmp(command, "voice.configure_tts")) {
        cJSON *p = muse_tts_configure(params);
        if (!p)
            return failure("invalid_params", "TTS must be idle; URL and automatic must be valid");
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "ok", true);
        cJSON_AddItemToObject(r, "payload", p);
        return r;
    }
#endif
    if (!strcmp(command, "voice.cancel")) {
        muse_input_cancel();
        muse_audio_record_end(true);
        muse_voice_cancel();
        muse_tts_cancel();
    } else if (!strcmp(command, "audio.stop"))
        muse_audio_record_end(true);
    else if (!strcmp(command, "audio.status")) {
    } else if (!strcmp(command, "audio.set_output")) {
        cJSON *v = cJSON_GetObjectItemCaseSensitive(params, "output");
        if (!cJSON_IsString(v) ||
            (strcmp(v->valuestring, "speaker") && strcmp(v->valuestring, "headphone")))
            return failure("invalid_params", "Output must be speaker or headphone");
        if (!ready)
            return failure("not_ready", "Audio codec is not ready");
        if (busy)
            return failure("busy", "Stop playback before changing output");
        speaker_output = !strcmp(v->valuestring, "speaker");
        muse_board_speaker_enable(speaker_output);
        printf("MUSE AUDIO_OUTPUT route=%s pa_enabled=%u analog=single_ended\r\n",
               speaker_output ? "speaker" : "headphone", speaker_output ? 1U : 0U);
    } else if (!strcmp(command, "audio.set_volume")) {
        cJSON *v = cJSON_GetObjectItemCaseSensitive(params, "volume");
        if (!cJSON_IsNumber(v) || v->valuedouble != v->valueint || v->valueint < 0 ||
            v->valueint > 100)
            return failure("invalid_params", "Volume must be 0-100");
        if (!ready)
            return failure("not_ready", "Audio codec is not ready");
        if (wave_player_set_volume(v->valueint))
            return failure("codec_error", "Could not set speaker volume");
        volume = v->valueint;
    } else {
        if (!ready)
            return failure("not_ready", "Audio codec is not ready");
        unsigned kind = 0, seconds = 2;
        bool send = !strcmp(command, "voice.record");
        if (send)
            kind = RECORD;
        else if (!strcmp(command, "audio.play_url"))
            kind = PLAY_URL;
        else
            return failure("unsupported_command", "Unknown audio command");
        cJSON *duration = cJSON_GetObjectItemCaseSensitive(params, "seconds"),
              *url = cJSON_GetObjectItemCaseSensitive(params, "url");
        if (duration) {
            if (!cJSON_IsNumber(duration) || duration->valuedouble != duration->valueint ||
                duration->valueint < 1 || duration->valueint > 15)
                return failure("invalid_params", "Seconds must be 1-15");
            seconds = duration->valueint;
        }
        if (kind == PLAY_URL &&
            (!cJSON_IsString(url) || !url->valuestring || strlen(url->valuestring) > 2047 ||
             strpbrk(url->valuestring, "\r\n") ||
             (strncmp(url->valuestring, "http://", 7) && strncmp(url->valuestring, "https://", 8))))
            return failure("invalid_params", "A valid HTTP(S) audio URL is required");
        if (send && (!muse_noise_connected || muse_voice_busy()))
            return failure("voice_unavailable", "Muse must be connected with no active voice turn");
        if (session && (!id || strlen(id) > 127))
            return failure("invalid_params", "Invalid request id");
        taskENTER_CRITICAL();
        bool occupied = busy;
        if (!occupied) {
            busy = true;
            cancel_job = end_record = false;
        }
        taskEXIT_CRITICAL();
        if (occupied)
            return failure("busy", "An audio operation is already running");
        audio_job_t *j = allocate_job();
        if (!j) {
            busy = false;
            return failure("out_of_memory", "Could not allocate audio job");
        }
        j->kind = kind;
        j->seconds = seconds;
        j->send = send;
        j->session = session;
        j->voice_session = send ? muse_noise_session_id() : 0;
        if (id)
            snprintf(j->id, sizeof(j->id), "%s", id);
        if (kind == PLAY_URL)
            strcpy(j->url, url->valuestring);
        voice_capture_job = send;
        cJSON *accepted = cJSON_CreateObject();
        if (!accepted || !cJSON_AddBoolToObject(accepted, "_async", true)) {
            cJSON_Delete(accepted);
            free(j);
            voice_capture_job = false;
            busy = false;
            return failure("out_of_memory", "Could not allocate async result");
        }
        if (xQueueSend(jobs, &j, 0) != pdTRUE) {
            cJSON_Delete(accepted);
            free(j);
            voice_capture_job = false;
            busy = false;
            return failure("busy", "Audio queue is full");
        }
        return accepted;
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    cJSON_AddItemToObject(r, "payload", muse_audio_status());
    return r;
}
void muse_audio_record_end(bool cancel)
{
    end_record = true;
    if (cancel)
        cancel_job = true;
}
bool muse_audio_busy(void)
{
    return busy;
}
bool muse_audio_recording(void)
{
    return capturing;
}
uint32_t muse_audio_recording_ms(void)
{
    return capturing ? samples_recorded * 1000 / RATE : 0;
}
uint32_t muse_audio_recorded_ms(void)
{
    return samples_recorded * 1000 / RATE;
}
bool muse_audio_voice_capture(void)
{
    return voice_capture_job;
}
bool muse_audio_play_owned(uint8_t *data, size_t length, uint32_t epoch)
{
    if (!ready || !data || !length || length > 2097152 || !muse_tts_current(epoch))
        return false;
    taskENTER_CRITICAL();
    bool occupied = busy;
    if (!occupied) {
        busy = true;
        cancel_job = end_record = false;
    }
    taskEXIT_CRITICAL();
    if (occupied)
        return false;
    audio_job_t *j = allocate_job();
    if (!j) {
        busy = false;
        return false;
    }
    j->kind = PLAY_OWNED;
    j->data = data;
    j->length = length;
    j->tts_epoch = epoch;
    if (xQueueSend(jobs, &j, 0) != pdTRUE) {
        free(j);
        busy = false;
        return false;
    }
    return true;
}
