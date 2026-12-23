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

/* The last photo, in its own partition (photo_store.h). */

#include "photo_store.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "owner_data.h"

static const char *TAG = "link.photo_store";

#define MAGIC "MGPH"
#define VERSION 1
#define SECTOR 4096
#define CHECK_CHUNK 4096          /* read back this much at a time */
#define CLOCK_SET_UNIX 1704067200 /* the firmware's unset-clock cutoff (app.c's): a clock before it was never set */

static const esp_partition_t *s_part;
static esp_err_t s_part_err = ESP_FAIL;   /* why there's no s_part (ESP_ERR_NOT_SUPPORTED: the table has none) */
static SemaphoreHandle_t s_lock;   /* one save or load at a time, and photo_store_close() waits for it */
static atomic_bool s_closed;       /* photo_store_close(), until photo_store_reopen() or the restart */
static atomic_uint s_generation;   /* photo_store_close()s so far: photo_store_generation() */
/* This boot's photo: when it was saved, by the uptime clock, and which (its CRC), for its age without a set clock. */
static int64_t s_saved_us;
static uint32_t s_saved_crc;
static bool s_saved;
/* Past this boot's photo: sectors an older one may have left bytes in, for photo_store_tidy(). */
static size_t s_tidy_from;
static bool s_tidy_owed;

void photo_store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        s_part_err = ESP_ERR_NO_MEM;
        ESP_LOGW(TAG, "no memory for the photo store's lock: photos aren't kept");
        return;
    }
    esp_err_t err = esp_partition_find_first_err(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)PHOTO_STORE_SUBTYPE,
                                                 PHOTO_STORE_LABEL, &s_part);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "photo partition: %u KB at 0x%x", (unsigned)(s_part->size / 1024), (unsigned)s_part->address);
    } else if (err == ESP_ERR_NOT_FOUND) {
        s_part_err = ESP_ERR_NOT_SUPPORTED;
        ESP_LOGI(TAG, "no photo partition in this table: photos aren't kept");
    } else {
        /* A lookup that failed isn't a table without the partition. Its other codes mean something else here
         * (ESP_ERR_INVALID_STATE: changing hands), so they read as ESP_FAIL. */
        s_part_err = err == ESP_ERR_NO_MEM ? ESP_ERR_NO_MEM : ESP_FAIL;
        ESP_LOGW(TAG, "photo partition lookup failed (%s): photos aren't kept", esp_err_to_name(err));
    }
}

bool photo_store_present(void)
{
    return s_part != NULL;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | get16(p + 2) << 16;
}

static int64_t now_unix(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec >= CLOCK_SET_UNIX ? (int64_t)tv.tv_sec : 0;
}

/* The CRC-32 of len bytes of the partition from off, read in chunks; false if a read failed. */
static bool flash_crc(size_t off, size_t len, uint32_t *crc)
{
    uint8_t *buf = malloc(CHECK_CHUNK);
    if (!buf) return false;
    uint32_t c = 0;
    bool ok = true;
    for (size_t at = 0; at < len && ok; at += CHECK_CHUNK) {
        size_t n = len - at < CHECK_CHUNK ? len - at : CHECK_CHUNK;
        ok = esp_partition_read(s_part, off + at, buf, n) == ESP_OK;
        if (ok) c = esp_rom_crc32_le(c, buf, n);
    }
    free(buf);
    *crc = c;
    return ok;
}

/* [0, len) in whole sectors. */
static size_t span(size_t len)
{
    size_t n = (len + SECTOR - 1) / SECTOR * SECTOR;
    return n > s_part->size ? s_part->size : n;
}

/* The sectors that hold [0, len): the header's first. */
static esp_err_t erase(size_t len)
{
    return esp_partition_erase_range(s_part, 0, span(len));
}

/* The gadget is changing hands: from an owner's forget until the restart, and until a wipe the last run left
 * unfinished (owner_data_resume()) has erased the partition. Its photo is the last owner's. */
static bool handing_over(void)
{
    return atomic_load(&s_closed) || owner_data_restart_owed() || owner_data_raw_owed(PHOTO_STORE_LABEL);
}

uint32_t photo_store_generation(void)
{
    return atomic_load(&s_generation);
}

void photo_store_close(void)
{
    atomic_store(&s_closed, true);
    atomic_fetch_add(&s_generation, 1);
    if (s_lock) {
        /* The save under way, if any, ends first (flash writes, a few seconds at most): it sees the close and erases
         * what it wrote, so nothing of it lands after the wipe. */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_tidy_owed = false;   /* the owner change's wipe takes the whole partition */
        xSemaphoreGive(s_lock);
    }
}

void photo_store_reopen(void)
{
    atomic_store(&s_closed, false);
}

static esp_err_t save_locked(const uint8_t *jpeg, size_t len, const photo_store_meta_t *meta, int64_t taken_us,
                             uint32_t generation);
static esp_err_t load_locked(uint8_t **jpeg, size_t *len, photo_store_meta_t *meta, int64_t *age_s);

esp_err_t photo_store_save_for(const uint8_t *jpeg, size_t len, const photo_store_meta_t *meta, uint32_t generation)
{
    /* The uptime clock now, with the wall clock the caller just read for meta: both ages start at this moment. */
    int64_t taken_us = esp_timer_get_time();
    if (!s_part) return s_part_err;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = save_locked(jpeg, len, meta, taken_us, generation);
    xSemaphoreGive(s_lock);
    return err;
}


esp_err_t photo_store_load(uint8_t **jpeg, size_t *len, photo_store_meta_t *meta, int64_t *age_s)
{
    *jpeg = NULL;
    *len = 0;
    if (age_s) *age_s = -1;
    if (!s_part) return s_part_err;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = load_locked(jpeg, len, meta, age_s);
    xSemaphoreGive(s_lock);
    return err;
}

static esp_err_t save_locked(const uint8_t *jpeg, size_t len, const photo_store_meta_t *meta, int64_t taken_us,
                             uint32_t generation)
{
    if (!len || len > s_part->size - PHOTO_STORE_HEADER) return ESP_ERR_INVALID_SIZE;
    /* An owner change wipes the partition: a photo taken meanwhile, or for an owner before the last change (one
     * that closed and opened again since the photo was taken), is the last owner's. Checked under the lock. */
    if (handing_over() || atomic_load(&s_generation) != generation) return ESP_ERR_INVALID_STATE;
    int64_t start = esp_timer_get_time();
    s_saved = false;
    uint32_t crc = esp_rom_crc32_le(0, jpeg, len), back = 0;
    esp_err_t err = erase(PHOTO_STORE_HEADER + len);
    if (err == ESP_OK) err = esp_partition_write(s_part, PHOTO_STORE_HEADER, jpeg, len);
    if (err == ESP_OK) err = flash_crc(PHOTO_STORE_HEADER, len, &back) ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK && back != crc) err = ESP_ERR_INVALID_CRC;
    uint8_t h[PHOTO_STORE_HEADER] = {0}, got[PHOTO_STORE_HEADER];
    if (err == ESP_OK) {
        memcpy(h, MAGIC, 4);
        h[4] = VERSION;
        h[5] = (uint8_t)(meta->quality < 0 ? 0 : meta->quality > 100 ? 100 : meta->quality);
        put32(h + 8, (uint32_t)len);
        put16(h + 12, (uint32_t)meta->width);
        put16(h + 14, (uint32_t)meta->height);
        int64_t at = meta->taken_unix;
        put32(h + 16, (uint32_t)at);
        put32(h + 20, (uint32_t)((uint64_t)at >> 32));
        put32(h + 24, crc);
        put32(h + 28, esp_rom_crc32_le(0, h, 28));
        err = esp_partition_write(s_part, 0, h, sizeof(h));
    }
    if (err == ESP_OK) err = esp_partition_read(s_part, 0, got, sizeof(got));
    if (err == ESP_OK && memcmp(got, h, sizeof(h)) != 0) err = ESP_ERR_INVALID_CRC;
    if (err == ESP_OK && handing_over()) err = ESP_ERR_INVALID_STATE;   /* it changed hands meanwhile: none stays */
    if (err != ESP_OK) {
        /* No photo then, never part of one: what it wrote goes, the header first. What a larger last photo had past
         * that is owed to the tidy, as after a save. */
        (void)erase(PHOTO_STORE_HEADER + len);
        size_t from = span(PHOTO_STORE_HEADER + len);
        s_tidy_from = s_tidy_owed && s_tidy_from < from ? s_tidy_from : from;
        s_tidy_owed = true;
        ESP_LOGW(TAG, "photo not kept: %s", esp_err_to_name(err));
        return err;
    }
    s_saved_us = taken_us;
    s_saved_crc = crc;
    s_saved = true;
    s_tidy_from = span(PHOTO_STORE_HEADER + len);
    s_tidy_owed = true;
    ESP_LOGI(TAG, "photo kept: %u bytes, %dx%d, in %d ms", (unsigned)len, meta->width, meta->height,
             (int)((esp_timer_get_time() - start) / 1000));
    return ESP_OK;
}

static esp_err_t load_locked(uint8_t **jpeg, size_t *len, photo_store_meta_t *meta, int64_t *age_s)
{
    if (handing_over()) return ESP_ERR_INVALID_STATE;
    uint8_t h[PHOTO_STORE_HEADER];
    if (esp_partition_read(s_part, 0, h, sizeof(h)) != ESP_OK) return ESP_FAIL;
    uint32_t n = get32(h + 8);
    if (memcmp(h, MAGIC, 4) != 0 || h[4] != VERSION || get32(h + 28) != esp_rom_crc32_le(0, h, 28) || !n
        || n > s_part->size - PHOTO_STORE_HEADER) {
        return ESP_ERR_NOT_FOUND;   /* blank (none kept yet, or a save cut short) or damaged */
    }
    uint8_t *buf = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return ESP_ERR_NO_MEM;
    if (esp_partition_read(s_part, PHOTO_STORE_HEADER, buf, n) != ESP_OK) {
        free(buf);
        return ESP_FAIL;
    }
    uint32_t crc = esp_rom_crc32_le(0, buf, n);
    if (crc != get32(h + 24)) {
        free(buf);
        return ESP_ERR_NOT_FOUND;
    }
    int64_t taken = (int64_t)((uint64_t)get32(h + 16) | (uint64_t)get32(h + 20) << 32);
    *meta = (photo_store_meta_t){ .width = (int)get16(h + 12), .height = (int)get16(h + 14), .quality = h[5],
                                  .taken_unix = taken };
    if (age_s) {
        int64_t now = now_unix();
        if (s_saved && crc == s_saved_crc) {
            *age_s = (esp_timer_get_time() - s_saved_us) / 1000000;   /* this boot's: the uptime clock */
        } else if (taken >= CLOCK_SET_UNIX && now >= taken) {
            *age_s = now - taken;   /* any other time (one no save writes) is unknown, never an overflow */
        }
    }
    *jpeg = buf;
    *len = n;
    return ESP_OK;
}

void photo_store_tidy(void)
{
    if (!s_part) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* Changing hands, or a wipe mark that couldn't be read: not now, and still owed (photo_store_close() clears it,
     * as the owner change's wipe takes the whole partition). */
    bool go = s_tidy_owed && !handing_over();   /* asked once: the mark's read can differ the next time */
    uint8_t *buf = go ? malloc(SECTOR) : NULL;
    int erased = 0;
    const char *failed = go && !buf ? "no memory" : NULL;
    /* Until an owner change, whose wipe takes the whole partition: photo_store_close() waits a sector at most. What
     * it couldn't do (no memory, a read or an erase that failed) stays owed, from the sector it stopped at, for the
     * next tidy; the next save sets what's owed anew. */
    for (size_t at = s_tidy_from; buf; at += SECTOR) {
        if (atomic_load(&s_closed)) break;   /* the close clears what's owed once it has the lock */
        if (at + SECTOR > s_part->size) {
            s_tidy_owed = false;
            break;
        }
        if (esp_partition_read(s_part, at, buf, SECTOR) != ESP_OK) {
            failed = "a read";
            break;
        }
        size_t n = SECTOR;
        while (n && buf[n - 1] == 0xFF) n--;
        if (n) {   /* blank already: no erase, no wear */
            if (esp_partition_erase_range(s_part, at, SECTOR) != ESP_OK) {
                failed = "an erase";
                break;
            }
            erased++;
        }
        s_tidy_from = at + SECTOR;
    }
    free(buf);
    xSemaphoreGive(s_lock);
    if (erased) ESP_LOGI(TAG, "%d sectors of an older photo erased", erased);
    if (failed) ESP_LOGW(TAG, "an older photo's sectors not all erased (%s failed): again at the next tidy", failed);
}

int64_t photo_store_now_unix(void)
{
    return now_unix();
}
