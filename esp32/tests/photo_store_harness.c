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

/* main/photo_store.c for test_photo_store.py, against a partition in RAM that
 * behaves like NOR flash (an erase sets 0xFF, a write only clears bits) and
 * can lose power mid-write: a photo reads back as written, a new one replaces
 * it (what the last one left past it erased after the reply), a cut-short
 * save, a write that doesn't read back or a damaged byte leaves no photo
 * (never part of one), a table without the partition keeps none (and a store
 * that couldn't start isn't taken for one), an owner change's wipe leaves
 * none, and no photo is kept or handed out while the gadget changes hands. */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "photo_store_fakes.h"
#include "photo_store.c"   /* its statics, for a reboot */

#define PART_SIZE 0x26000
#define SECTOR 4096

static uint8_t flash[PART_SIZE];
static esp_partition_t part = { .address = 0xFDA000, .size = PART_SIZE, .label = "photo" };
static bool table_has_photo = true, no_mutex;
static esp_err_t lookup_err = ESP_OK;   /* the partition lookup's own failure (the table couldn't be read) */
static long cut_after = -1;      /* the power goes after this many more bytes written; -1 never */
static bool cut;
static long stuck_at = -1;       /* a byte that won't program: the write says it did, and it stays as it was */
static int header_writes;
static bool owner_changing, change_owner_at_header, forget_at_header, wipe_owed;
static pthread_mutex_t s_mutex;
/* owner_data.c's forget, on its own task (photo_store_close() while a save holds the lock), and how far it got. */
static _Thread_local bool is_forget_task;
static pthread_t forget_thread;
static pthread_mutex_t forget_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t forget_moved = PTHREAD_COND_INITIALIZER;
static enum { FORGET_IDLE, FORGET_WAITING, FORGET_DONE } forget_state;

static void set_forget_state(int state)
{
    pthread_mutex_lock(&forget_lock);
    forget_state = state;
    pthread_cond_broadcast(&forget_moved);
    pthread_mutex_unlock(&forget_lock);
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    static bool made;
    if (no_mutex) return NULL;
    if (!made) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);   /* a take by its holder or a stray give fails */
        pthread_mutex_init(&s_mutex, &attr);
        made = true;
    }
    return &s_mutex;
}

int xSemaphoreTake(SemaphoreHandle_t s, unsigned ticks)
{
    assert(ticks == portMAX_DELAY);
    if (is_forget_task) {
        assert(atomic_load(&s_closed));   /* closed before it waits, so the save under way sees it */
        set_forget_state(FORGET_WAITING);
    }
    int rc = pthread_mutex_lock(s);
    assert(rc == 0);
    (void)rc;
    return pdTRUE;
}

int xSemaphoreGive(SemaphoreHandle_t s)
{
    int rc = pthread_mutex_unlock(s);
    assert(rc == 0);
    (void)rc;
    return pdTRUE;
}
static int64_t now_us, clock_unix;
static int erases;
static int erase_fails_at = -1;   /* this erase (by count) fails, once */
static long read_fails_at = -1;   /* a read at this offset fails, once */

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "err";
}

int64_t esp_timer_get_time(void)
{
    return now_us;
}

int fake_gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    tv->tv_sec = clock_unix;
    tv->tv_usec = 0;
    return 0;
}

/* zlib's CRC-32, as the ROM's esp_rom_crc32_le(0, ...) is. */
uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    crc = ~crc;
    while (len--) {
        crc ^= *buf++;
        for (int i = 0; i < 8; i++) crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

bool owner_data_restart_owed(void)
{
    return owner_changing;
}

bool owner_data_raw_owed(const char *label)
{
    assert(!strcmp(label, "photo"));
    return wipe_owed;
}

esp_err_t esp_partition_find_first_err(esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label,
                                       const esp_partition_t **partition)
{
    assert(type == ESP_PARTITION_TYPE_DATA && subtype == 0x50 && !strcmp(label, "photo"));
    *partition = lookup_err == ESP_OK && table_has_photo ? &part : NULL;
    return lookup_err != ESP_OK ? lookup_err : table_has_photo ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t len)
{
    assert(p == &part && off % SECTOR == 0 && len % SECTOR == 0 && off + len <= PART_SIZE);
    if (cut) return ESP_FAIL;
    if (erases == erase_fails_at) {
        erase_fails_at = -1;
        return ESP_FAIL;
    }
    memset(flash + off, 0xFF, len);
    erases++;
    return ESP_OK;
}

static bool erased(size_t from, size_t to)
{
    for (size_t i = from; i < to; i++) {
        if (flash[i] != 0xFF) return false;
    }
    return true;
}

/* The forget: back from photo_store_close() only once the save has ended, having erased what it wrote. */
static void *forget_task(void *arg)
{
    (void)arg;
    is_forget_task = true;
    photo_store_close();
    assert(erased(0, PART_SIZE));
    set_forget_state(FORGET_DONE);
    return NULL;
}

esp_err_t esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t len)
{
    assert(p == &part && off + len <= PART_SIZE);
    if (off == 0) header_writes++;
    if (off == 0 && change_owner_at_header) owner_changing = true;   /* a forget starts while the photo is written */
    if (off == 0 && forget_at_header) {
        /* A forget on another task while the photo is written: the save holds the lock, so it has to wait. */
        forget_at_header = false;
        int rc = pthread_create(&forget_thread, NULL, forget_task, NULL);
        assert(rc == 0);
        (void)rc;
        pthread_mutex_lock(&forget_lock);
        while (forget_state == FORGET_IDLE) pthread_cond_wait(&forget_moved, &forget_lock);
        assert(forget_state == FORGET_WAITING);
        pthread_mutex_unlock(&forget_lock);
    }
    const uint8_t *s = src;
    for (size_t i = 0; i < len; i++) {
        if (cut || cut_after == 0) {
            cut = true;
            return ESP_FAIL;
        }
        if (cut_after > 0) cut_after--;
        if ((long)(off + i) != stuck_at) flash[off + i] &= s[i];
    }
    return ESP_OK;
}

esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t len)
{
    assert(p == &part && off + len <= PART_SIZE);
    if (cut) return ESP_FAIL;
    if ((long)off == read_fails_at) {
        read_fails_at = -1;
        return ESP_FAIL;
    }
    memcpy(dst, flash + off, len);
    return ESP_OK;
}

static uint8_t *jpeg_of(size_t len, int seed)
{
    uint8_t *j = malloc(len);
    for (size_t i = 0; i < len; i++) j[i] = (uint8_t)(i * 31 + seed);
    return j;
}

static void expect_photo(const uint8_t *want, size_t len, int w, int h, int q)
{
    uint8_t *got;
    size_t n;
    photo_store_meta_t m;
    int64_t age;
    assert(photo_store_load(&got, &n, &m, &age) == ESP_OK);
    assert(n == len && !memcmp(got, want, len) && m.width == w && m.height == h && m.quality == q);
    free(got);
}

static void expect_none(void)
{
    uint8_t *got = (uint8_t *)1;
    size_t n = 1;
    photo_store_meta_t m;
    assert(photo_store_load(&got, &n, &m, NULL) == ESP_ERR_NOT_FOUND && !got && !n);
}

/* The header's length and time rewritten with a valid CRC, as only a crafted partition could. */
static void forge_header(uint32_t len, int64_t taken)
{
    put32(flash + 8, len);
    put32(flash + 16, (uint32_t)taken);
    put32(flash + 20, (uint32_t)((uint64_t)taken >> 32));
    put32(flash + 28, esp_rom_crc32_le(0, flash, 28));
}

/* A save for the owner now. */
static esp_err_t save_now(const uint8_t *jpeg, size_t len, const photo_store_meta_t *meta)
{
    return photo_store_save_for(jpeg, len, meta, photo_store_generation());
}

/* A restart (after a power cut, say): the next boot finds what reached the flash and nothing this run kept in RAM. */
static void reboot(void)
{
    cut = false;
    cut_after = -1;
    s_part = NULL;
    atomic_store(&s_closed, false);
    s_saved = false;
    s_saved_us = 0;
    s_saved_crc = 0;
    s_tidy_owed = false;   /* what was owed to the tidy, in RAM */
    s_tidy_from = 0;
    photo_store_init();
}

int main(void)
{
    memset(flash, 0xFF, sizeof(flash));
    photo_store_init();
    assert(photo_store_present());
    expect_none();   /* blank: none kept yet */

    /* A photo reads back as written: its bytes, size, quality. The age is this boot's, by the uptime clock, even
     * with no wall clock. */
    clock_unix = 0;
    now_us = 5000000;
    size_t len1 = 153600;   /* the cap */
    uint8_t *one = jpeg_of(len1, 1);
    photo_store_meta_t m1 = { .width = 640, .height = 480, .quality = 85, .taken_unix = 0 };
    assert(save_now(one, len1, &m1) == ESP_OK);
    expect_photo(one, len1, 640, 480, 85);
    now_us += 42 * 1000000LL;
    {
        uint8_t *got;
        size_t n;
        photo_store_meta_t m;
        int64_t age = 0;
        assert(photo_store_load(&got, &n, &m, &age) == ESP_OK && age == 42);
        free(got);
    }
    /* The header and the JPEG are where photo_store.h says, little-endian. */
    assert(!memcmp(flash, "MGPH", 4) && flash[4] == 1 && flash[5] == 85);
    assert((flash[8] | flash[9] << 8 | flash[10] << 16 | (uint32_t)flash[11] << 24) == len1);
    assert(!memcmp(flash + 32, one, len1));

    /* A new photo replaces it: a smaller one, with a set clock this time. What's left of the last one past it goes
     * once the reply is out, the new one staying; blank sectors aren't erased again. */
    clock_unix = 1797650000;
    size_t len2 = 40000;
    uint8_t *two = jpeg_of(len2, 2);
    photo_store_meta_t m2 = { .width = 320, .height = 240, .quality = 100, .taken_unix = clock_unix };
    assert(save_now(two, len2, &m2) == ESP_OK);
    expect_photo(two, len2, 320, 240, 100);
    photo_store_tidy();
    assert(erased(span(32 + len2), PART_SIZE));
    expect_photo(two, len2, 320, 240, 100);
    erases = 0;
    assert(save_now(two, len2, &m2) == ESP_OK);
    photo_store_tidy();
    assert(erases == 1 && erased(span(32 + len2), PART_SIZE));   /* the save's own erase only */
    expect_photo(two, len2, 320, 240, 100);

    /* A tidy that fails part-way, at an erase or at a read, keeps the rest owed: the next one finishes it, from where
     * it stopped. A larger save meanwhile sets what's owed anew, and its photo stays. */
    for (int how = 0; how < 3; how++) {
        assert(save_now(one, len1, &m1) == ESP_OK && save_now(two, len2, &m2) == ESP_OK);
        size_t past = span(32 + len2);
        if (how == 1) read_fails_at = (long)(past + SECTOR);
        else erase_fails_at = erases + 1;   /* its second sector's */
        photo_store_tidy();
        assert(!erased(past, PART_SIZE) && erased(past, past + SECTOR));
        expect_photo(two, len2, 320, 240, 100);
        if (how == 2) {
            assert(save_now(one, len1, &m1) == ESP_OK);
            photo_store_tidy();
            expect_photo(one, len1, 640, 480, 85);
            assert(save_now(two, len2, &m2) == ESP_OK);
        }
        erases = 0;
        photo_store_tidy();
        assert(erased(past, PART_SIZE));
        expect_photo(two, len2, 320, 240, 100);
        erases = 0;
        photo_store_tidy();   /* nothing owed now */
        assert(erases == 0);
    }

    /* A wipe mark that can't be read at the tidy (owner_data_raw_owed() says owed): nothing erased, still owed; the
     * next tidy, with no save between, erases it. */
    assert(save_now(one, len1, &m1) == ESP_OK && save_now(two, len2, &m2) == ESP_OK);
    {
        size_t past = span(32 + len2);
        wipe_owed = true;
        erases = 0;
        photo_store_tidy();
        assert(erases == 0 && !erased(past, PART_SIZE));
        wipe_owed = false;
        photo_store_tidy();
        assert(erased(past, PART_SIZE));
        expect_photo(two, len2, 320, 240, 100);
    }

    /* A smaller save that fails after a larger photo: none kept, and what the larger one had past it is owed to the
     * tidy, which erases it. */
    assert(save_now(one, len1, &m1) == ESP_OK);
    photo_store_tidy();
    stuck_at = 32 + 100;
    assert(save_now(two, len2, &m2) == ESP_ERR_INVALID_CRC);
    stuck_at = -1;
    assert(!erased(0, PART_SIZE));   /* the larger one's tail */
    photo_store_tidy();
    assert(erased(0, PART_SIZE));
    expect_none();
    assert(save_now(two, len2, &m2) == ESP_OK);

    /* After a restart the age comes from the wall clock; with none set it's unknown. */
    reboot();
    clock_unix += 600;
    {
        uint8_t *got;
        size_t n;
        photo_store_meta_t m;
        int64_t age = 0;
        assert(photo_store_load(&got, &n, &m, &age) == ESP_OK && age == 600 && m.taken_unix == 1797650000);
        free(got);
        reboot();
        clock_unix = 0;
        assert(photo_store_load(&got, &n, &m, &age) == ESP_OK && age == -1);
        free(got);
    }

    /* Power lost while the JPEG is written, or while the header is (every byte of it): no photo, never part of
     * one; the last photo went with the first erase. */
    for (long at = 0; at < (long)len1 + 32; at += at >= (long)len1 ? 1 : 9973) {
        if (at > (long)len1 - 9973 && at < (long)len1) at = (long)len1;
        assert(save_now(two, len2, &m2) == ESP_OK);
        cut_after = at;
        assert(save_now(one, len1, &m1) != ESP_OK);
        reboot();
        expect_none();
    }
    /* ... and a whole save after that works again. */
    assert(save_now(one, len1, &m1) == ESP_OK);
    expect_photo(one, len1, 640, 480, 85);

    /* A damaged byte, in the JPEG or the header, and there's no photo. */
    flash[32 + 1000] ^= 0x10;
    expect_none();
    assert(save_now(one, len1, &m1) == ESP_OK);
    flash[14] ^= 0x01;   /* the height */
    expect_none();

    /* A header with a valid CRC but values no save writes: a length past the partition is no photo, read no
     * further; a time before the clock cutoff or past now is an unknown age, never an overflow. */
    assert(save_now(two, len2, &m2) == ESP_OK);
    forge_header(PART_SIZE - 32 + 1, m2.taken_unix);
    reboot();
    expect_none();
    clock_unix = 1797650600;
    const int64_t odd_times[] = { INT64_MIN, INT64_MAX };
    for (size_t i = 0; i < sizeof(odd_times) / sizeof(odd_times[0]); i++) {
        forge_header(len2, odd_times[i]);
        reboot();
        uint8_t *got;
        size_t n;
        photo_store_meta_t m;
        int64_t age = 0;
        assert(photo_store_load(&got, &n, &m, &age) == ESP_OK && n == len2 && age == -1);
        free(got);
    }

    /* A write that says it worked but didn't (a byte that won't program), in the JPEG or the header: the save reads
     * it back, fails and erases what it wrote; a JPEG that didn't read back never gets a header. */
    assert(save_now(two, len2, &m2) == ESP_OK);
    stuck_at = 32 + 5000;
    header_writes = 0;
    assert(save_now(one, len1, &m1) == ESP_ERR_INVALID_CRC && header_writes == 0 && erased(0, PART_SIZE));
    stuck_at = 14;   /* the height's low byte */
    assert(save_now(one, len1, &m1) == ESP_ERR_INVALID_CRC && erased(0, PART_SIZE));
    stuck_at = -1;
    reboot();
    expect_none();

    /* Too large for the partition, or empty: refused, nothing changed. */
    assert(save_now(two, len2, &m2) == ESP_OK);
    uint8_t *big = jpeg_of(PART_SIZE, 3);
    assert(save_now(big, PART_SIZE - 32 + 1, &m1) == ESP_ERR_INVALID_SIZE);
    assert(save_now(big, 0, &m1) == ESP_ERR_INVALID_SIZE);
    expect_photo(two, len2, 320, 240, 100);
    free(big);

    /* An owner change: while it's on (until the restart) no photo is kept or handed out; one that starts while a
     * photo is written leaves nothing of it; its wipe erases the partition raw, and then there's none. */
    owner_changing = true;
    assert(save_now(one, len1, &m1) == ESP_ERR_INVALID_STATE);
    {
        uint8_t *got;
        size_t n;
        photo_store_meta_t m;
        assert(photo_store_load(&got, &n, &m, NULL) == ESP_ERR_INVALID_STATE && !got);
    }
    owner_changing = false;
    change_owner_at_header = true;
    assert(save_now(one, len1, &m1) == ESP_ERR_INVALID_STATE);
    change_owner_at_header = false;
    owner_changing = false;
    expect_none();
    /* A boot whose last run left the wipe unfinished: until owner_data.c's resumed wipe has erased it (its mark
     * gone), the photo there isn't handed out, and none is kept. */
    assert(save_now(one, len1, &m1) == ESP_OK);
    reboot();
    wipe_owed = true;
    {
        uint8_t *got;
        size_t n;
        photo_store_meta_t m;
        assert(photo_store_load(&got, &n, &m, NULL) == ESP_ERR_INVALID_STATE && !got);
        assert(save_now(two, len2, &m2) == ESP_ERR_INVALID_STATE);
    }
    memset(flash, 0xFF, sizeof(flash));   /* main/owner_data.c's raw wipe, then its mark cleared */
    wipe_owed = false;
    reboot();
    expect_none();

    /* An owner change's forget while a photo is being kept: it waits for the save, which sees the close and erases
     * what it wrote, so nothing of it is left when the forget goes on; then nothing is kept or read until the
     * restart. */
    assert(save_now(two, len2, &m2) == ESP_OK);
    forget_at_header = true;
    assert(save_now(one, len1, &m1) == ESP_ERR_INVALID_STATE);
    pthread_join(forget_thread, NULL);
    assert(forget_state == FORGET_DONE);
    {
        uint8_t *got;
        size_t n;
        photo_store_meta_t m;
        assert(photo_store_load(&got, &n, &m, NULL) == ESP_ERR_INVALID_STATE && !got);
    }
    assert(save_now(two, len2, &m2) == ESP_ERR_INVALID_STATE);

    /* A first setup's: open again once its wipe is marked, closed by the mark until the wipe is done. A photo taken
     * for the owner before the change (its generation from then) is refused under the lock even once it's open,
     * nothing written or erased. */
    uint32_t before = photo_store_generation() - 1;
    wipe_owed = true;
    photo_store_reopen();
    assert(save_now(two, len2, &m2) == ESP_ERR_INVALID_STATE);
    memset(flash, 0xFF, sizeof(flash));
    wipe_owed = false;
    expect_none();
    erases = header_writes = 0;
    assert(photo_store_save_for(two, len2, &m2, before) == ESP_ERR_INVALID_STATE && erases == 0 && header_writes == 0);
    expect_none();
    assert(photo_store_save_for(two, len2, &m2, photo_store_generation()) == ESP_OK);
    expect_photo(two, len2, 320, 240, 100);
    reboot();

    /* A store that couldn't start says why, and only a table without the partition (an older one, kept by OTA) is
     * ESP_ERR_NOT_SUPPORTED, the answer a full flash fixes: no memory for its lock is ESP_ERR_NO_MEM, and a lookup
     * that failed is ESP_FAIL, never its own code (here ESP_ERR_INVALID_STATE, which means changing hands). */
    const struct {
        bool no_mutex;
        esp_err_t lookup, want;
        bool has_photo;
    } starts[] = {
        { true, ESP_OK, ESP_ERR_NO_MEM, true },
        { false, ESP_ERR_INVALID_STATE, ESP_FAIL, true },
        { false, ESP_OK, ESP_ERR_NOT_SUPPORTED, false },
    };
    for (size_t i = 0; i < sizeof(starts) / sizeof(starts[0]); i++) {
        no_mutex = starts[i].no_mutex;
        lookup_err = starts[i].lookup;
        table_has_photo = starts[i].has_photo;
        reboot();
        assert(!photo_store_present());
        assert(save_now(one, len1, &m1) == starts[i].want);
        uint8_t *got;
        size_t n;
        photo_store_meta_t m;
        assert(photo_store_load(&got, &n, &m, NULL) == starts[i].want && !got);
    }
    free(one);
    free(two);
    puts("ok");
    return 0;
}
