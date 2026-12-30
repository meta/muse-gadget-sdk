#include "muse_offline_notes.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "../muse_gadget_ble/mg_opus.h"
#include "../muse_gadget_ble/mg_queue.h"

#define NOTE_CODEC 0xe7
#define PACKET_BYTES MUSE_OFFLINE_PACKET_BYTES
#define HEADER_BYTES 8

static const char *TAG = "muse_offline";
static mg_queue_t s_queue;
static QueueHandle_t s_work;
static SemaphoreHandle_t s_done;
static SemaphoreHandle_t s_lock;
static bool s_ready;
static void (*s_feed)(void);

static uint32_t crc_update(uint32_t crc, const uint8_t *data, size_t n)
{
    while (n--) {
        crc ^= *data++;
        for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static uint32_t crc_time(uint32_t crc, uint64_t unix_ms)
{
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)(unix_ms >> (8 * i));
    return crc_update(crc, b, sizeof(b));
}

typedef enum { APPEND, APPEND_OPUS, POP, CLEAR } action_t;
typedef struct {
    const uint8_t *const *segs;
    size_t seg_packets;
    size_t packet_count;
    uint8_t header[HEADER_BYTES];
} opus_write_t;
typedef struct {
    action_t action;
    const uint8_t *data;
    opus_write_t opus;
    uint32_t bytes;
    uint64_t unix_ms;
    bool (*wanted)(void);
    bool ok;
} request_t;

static bool opus_feed(void *ctx, uint32_t off,
                      bool (*write)(void *wctx, uint32_t off, const void *buf, size_t n),
                      void *wctx)
{
    const opus_write_t *o = ctx;
    if (!write(wctx, off, o->header, HEADER_BYTES)) return false;
    off += HEADER_BYTES;
    size_t left = o->packet_count;
    size_t seg = 0;
    while (left) {
        size_t take = left < o->seg_packets ? left : o->seg_packets;
        if (!o->segs[seg]) return false;
        size_t n = take * PACKET_BYTES;
        if (!write(wctx, off, o->segs[seg], n)) return false;
        off += (uint32_t)n;
        left -= take;
        seg++;
    }
    return true;
}

static bool st_read(void *ctx, uint32_t off, void *buf, size_t n)
{
    return esp_partition_read(ctx, off, buf, n) == ESP_OK;
}

static bool st_write(void *ctx, uint32_t off, const void *buf, size_t n)
{
    return esp_partition_write(ctx, off, buf, n) == ESP_OK;
}

static bool st_erase(void *ctx, uint32_t off, size_t n)
{
    return esp_partition_erase_range(ctx, off, n) == ESP_OK;
}

static void flash_worker(void *arg)
{
    (void)arg;
    for (;;) {
        request_t *r;
        if (xQueueReceive(s_work, &r, portMAX_DELAY) != pdTRUE) continue;
        if (r->action == APPEND) {
            r->ok = mg_queue_append_at(&s_queue, NOTE_CODEC, 0, r->unix_ms, r->data, r->bytes);
        } else if (r->action == APPEND_OPUS) {
            r->ok = mg_queue_append_at_cb(&s_queue, NOTE_CODEC, 0, r->unix_ms, r->bytes, opus_feed, &r->opus);
        } else if (r->action == POP) {
            r->ok = mg_queue_pop(&s_queue);
        } else {
            r->ok = mg_queue_clear(&s_queue);
        }
        xSemaphoreGive(s_done);
    }
}

static bool run(request_t *r)
{
    if (!s_ready || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) return false;
    bool ok = (!r->wanted || r->wanted()) && xQueueSend(s_work, &r, portMAX_DELAY) == pdTRUE
              && xSemaphoreTake(s_done, portMAX_DELAY) == pdTRUE && r->ok;
    xSemaphoreGive(s_lock);
    return ok;
}

bool muse_offline_init(void (*feed)(void))
{
    s_feed = feed;
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x4d, "mg_queue");
    if (!part) {
        ESP_LOGE(TAG, "mg_queue partition missing");
        return false;
    }
    mg_store_t store = { .ctx = (void *)part, .size = part->size, .sector = part->erase_size,
                         .read = st_read, .write = st_write, .erase = st_erase };
    if (!mg_queue_mount(&s_queue, &store)) return false;
    for (unsigned i = 0; i < s_queue.count; i++) {
        if (s_queue.clips[i].codec != NOTE_CODEC) {
            ESP_LOGE(TAG, "queue contains an incompatible clip");
            return false;
        }
    }
    s_work = xQueueCreate(1, sizeof(request_t *));
    s_done = xSemaphoreCreateBinary();
    s_lock = xSemaphoreCreateMutex();
    if (!s_work || !s_done || !s_lock || xTaskCreate(flash_worker, "note_flash", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "flash worker could not start");
        return false;
    }
    s_ready = true;
    return true;
}

unsigned muse_offline_count(void)
{
    if (!s_ready || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) return 0;
    unsigned count = s_queue.count;
    xSemaphoreGive(s_lock);
    return count;
}

bool muse_offline_fits(size_t frames)
{
    size_t bytes = HEADER_BYTES + ((frames + MG_OPUS_FRAME_SAMPLES - 1) / MG_OPUS_FRAME_SAMPLES) * PACKET_BYTES;
    if (!s_ready || bytes > UINT32_MAX || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) return false;
    bool fits = mg_queue_fits(&s_queue, (uint32_t)bytes);
    bool empty = !s_queue.count;
    bool dirty = s_queue.dirty;
    xSemaphoreGive(s_lock);
    if (empty && !fits && !dirty) {
        request_t clear = { .action = CLEAR };
        if (!run(&clear)) return false;
        if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) return false;
        fits = mg_queue_fits(&s_queue, (uint32_t)bytes);
        xSemaphoreGive(s_lock);
    }
    return fits;
}

bool muse_offline_save(const int16_t *pcm, const int16_t *extra, size_t split, size_t frames, uint64_t unix_ms,
                       bool (*wanted)(void))
{
    size_t packets = (frames + MG_OPUS_FRAME_SAMPLES - 1) / MG_OPUS_FRAME_SAMPLES;
    size_t bytes = HEADER_BYTES + packets * PACKET_BYTES;
    if (!pcm || !frames || frames > UINT32_MAX || bytes > UINT32_MAX || !muse_offline_fits(frames)) return false;
    uint8_t *encoded = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mg_opus_enc_t *enc = heap_caps_malloc(sizeof(*enc), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!encoded || !enc || !mg_opus_enc_init(enc)) {
        free(encoded);
        free(enc);
        return false;
    }
    uint32_t n = (uint32_t)frames;
    for (int i = 0; i < 4; i++) encoded[i] = (uint8_t)(n >> (8 * i));
    int16_t block[MG_OPUS_FRAME_SAMPLES];
    bool ok = true;
    for (size_t p = 0; p < packets && ok; p++) {
        for (size_t i = 0; i < MG_OPUS_FRAME_SAMPLES; i++) {
            size_t at = p * MG_OPUS_FRAME_SAMPLES + i;
            block[i] = at >= frames ? 0 : at < split ? pcm[at] : extra[at - split];
        }
        ok = mg_opus_encode_bytes(enc, block, encoded + HEADER_BYTES + p * PACKET_BYTES, PACKET_BYTES) == PACKET_BYTES;
        if (p % 5 == 0) {
            if (s_feed) s_feed();
            vTaskDelay(1);
        }
    }
    if (ok) {
        uint32_t crc = crc_time(crc_update(UINT32_MAX, encoded, 4), unix_ms);
        crc = ~crc_update(crc, encoded + HEADER_BYTES, bytes - HEADER_BYTES);
        for (int i = 0; i < 4; i++) encoded[4 + i] = (uint8_t)(crc >> (8 * i));
        request_t r = { .action = APPEND, .data = encoded, .bytes = (uint32_t)bytes, .unix_ms = unix_ms,
                        .wanted = wanted };
        ok = run(&r);
    }
    free(enc);
    free(encoded);
    return ok;
}

bool muse_offline_save_opus(const uint8_t *const *segs, size_t seg_packets, size_t packet_count, size_t frames,
                            uint64_t unix_ms, bool (*wanted)(void))
{
    if (!segs || !seg_packets || !packet_count || !frames || frames > MUSE_OFFLINE_MAX_FRAMES) return false;
    size_t expected_packets = (frames + MG_OPUS_FRAME_SAMPLES - 1) / MG_OPUS_FRAME_SAMPLES;
    if (expected_packets != packet_count) return false;
    size_t bytes = HEADER_BYTES + packet_count * PACKET_BYTES;
    if (bytes > UINT32_MAX || !muse_offline_fits(frames)) return false;
    request_t r = {
        .action = APPEND_OPUS,
        .opus = { .segs = segs, .seg_packets = seg_packets, .packet_count = packet_count },
        .bytes = (uint32_t)bytes,
        .unix_ms = unix_ms,
        .wanted = wanted,
    };
    uint32_t n = (uint32_t)frames;
    for (int i = 0; i < 4; i++) r.opus.header[i] = (uint8_t)(n >> (8 * i));
    uint32_t crc = crc_time(crc_update(UINT32_MAX, r.opus.header, 4), unix_ms);
    size_t left = packet_count;
    size_t seg = 0;
    while (left) {
        size_t take = left < seg_packets ? left : seg_packets;
        if (!segs[seg]) return false;
        crc = crc_update(crc, segs[seg], take * PACKET_BYTES);
        left -= take;
        seg++;
    }
    crc = ~crc;
    for (int i = 0; i < 4; i++) r.opus.header[4 + i] = (uint8_t)(crc >> (8 * i));
    return run(&r);
}

bool muse_offline_load_opus(uint8_t **opus, size_t *packet_count, size_t *frames, uint64_t *unix_ms)
{
    if (!opus || !packet_count || !frames || !unix_ms) return false;
    if (!s_ready || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) return false;
    const mg_clip_t *clip = mg_queue_clip(&s_queue, 0);
    uint8_t hdr[HEADER_BYTES];
    if (!clip || clip->bytes < HEADER_BYTES || !mg_queue_read(&s_queue, 0, 0, hdr, sizeof(hdr))) {
        xSemaphoreGive(s_lock);
        return false;
    }
    uint32_t count = (uint32_t)hdr[0] | (uint32_t)hdr[1] << 8 | (uint32_t)hdr[2] << 16 | (uint32_t)hdr[3] << 24;
    uint32_t expected = (uint32_t)hdr[4] | (uint32_t)hdr[5] << 8 | (uint32_t)hdr[6] << 16 | (uint32_t)hdr[7] << 24;
    uint64_t recorded = mg_queue_clip_unix_ms(&s_queue, 0);
    uint32_t crc = crc_time(crc_update(UINT32_MAX, hdr, 4), recorded);
    size_t packets = ((size_t)count + MG_OPUS_FRAME_SAMPLES - 1) / MG_OPUS_FRAME_SAMPLES;
    if (!count || count > MUSE_OFFLINE_MAX_FRAMES || HEADER_BYTES + packets * PACKET_BYTES != clip->bytes) {
        xSemaphoreGive(s_lock);
        return false;
    }
    size_t payload_bytes = packets * PACKET_BYTES;
    uint8_t *buf = heap_caps_malloc(payload_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        xSemaphoreGive(s_lock);
        return false;
    }
    bool ok = true;
    const size_t chunk_packets = 64;
    for (size_t p = 0; p < packets && ok; p += chunk_packets) {
        size_t take = packets - p < chunk_packets ? packets - p : chunk_packets;
        size_t off = p * PACKET_BYTES;
        size_t n = take * PACKET_BYTES;
        ok = mg_queue_read(&s_queue, 0, HEADER_BYTES + (uint32_t)off, buf + off, n);
        if (ok) crc = crc_update(crc, buf + off, n);
        if (s_feed) s_feed();
    }
    if (!ok || ~crc != expected) {
        ESP_LOGE(TAG, "saved note failed integrity check");
        free(buf);
        xSemaphoreGive(s_lock);
        return false;
    }
    *opus = buf;
    *packet_count = packets;
    *frames = count;
    *unix_ms = recorded;
    xSemaphoreGive(s_lock);
    return true;
}

bool muse_offline_load(int16_t **pcm, size_t *frames, uint64_t *unix_ms)
{
    if (!s_ready || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) return false;
    const mg_clip_t *clip = mg_queue_clip(&s_queue, 0);
    uint8_t hdr[HEADER_BYTES];
    if (!clip || clip->bytes < HEADER_BYTES || !mg_queue_read(&s_queue, 0, 0, hdr, sizeof(hdr))) {
        xSemaphoreGive(s_lock);
        return false;
    }
    uint32_t count = (uint32_t)hdr[0] | (uint32_t)hdr[1] << 8 | (uint32_t)hdr[2] << 16 | (uint32_t)hdr[3] << 24;
    uint32_t expected = (uint32_t)hdr[4] | (uint32_t)hdr[5] << 8 | (uint32_t)hdr[6] << 16 | (uint32_t)hdr[7] << 24;
    uint64_t recorded = mg_queue_clip_unix_ms(&s_queue, 0);
    uint32_t crc = crc_time(crc_update(UINT32_MAX, hdr, 4), recorded);
    size_t packets = ((size_t)count + MG_OPUS_FRAME_SAMPLES - 1) / MG_OPUS_FRAME_SAMPLES;
    if (!count || count > MUSE_OFFLINE_MAX_FRAMES || HEADER_BYTES + packets * PACKET_BYTES != clip->bytes) {
        xSemaphoreGive(s_lock);
        return false;
    }
    int16_t *out = heap_caps_malloc(packets * MG_OPUS_FRAME_SAMPLES * sizeof(*out), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mg_opus_dec_t *dec = heap_caps_malloc(sizeof(*dec), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out || !dec || !mg_opus_dec_init(dec)) {
        free(out);
        free(dec);
        xSemaphoreGive(s_lock);
        return false;
    }
    bool ok = true;
    uint8_t packet[PACKET_BYTES];
    for (size_t p = 0; p < packets && ok; p++) {
        ok = mg_queue_read(&s_queue, 0, HEADER_BYTES + p * PACKET_BYTES, packet, sizeof(packet))
             && mg_opus_decode(dec, packet, sizeof(packet), out + p * MG_OPUS_FRAME_SAMPLES, MG_OPUS_FRAME_SAMPLES)
                == MG_OPUS_FRAME_SAMPLES;
        if (ok) crc = crc_update(crc, packet, sizeof(packet));
        if (p % 5 == 0) {
            if (s_feed) s_feed();
            vTaskDelay(1);
        }
    }
    free(dec);
    if (!ok || ~crc != expected) {
        ESP_LOGE(TAG, "saved note failed integrity check");
        free(out);
        xSemaphoreGive(s_lock);
        return false;
    }
    *pcm = out;
    *frames = count;
    *unix_ms = recorded;
    xSemaphoreGive(s_lock);
    return true;
}

bool muse_offline_pop(void)
{
    request_t r = { .action = POP };
    return run(&r);
}

bool muse_offline_forget(void)
{
    request_t r = { .action = CLEAR };
    return run(&r);
}
