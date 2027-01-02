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
#include "muse_clock.h"
#include "muse_owner_keys.h"

#include <string.h>
#include <sys/time.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#if CONFIG_MUSE_PHONE_TIME
#include <limits.h>
#include "esp_rtc_time.h"
#include "esp_system.h"
#include "esp_timer.h"
#endif

static const char *TAG = "muse_clock";

#define NVS_NS MUSE_CLOCK_NS   /* muse_owner_keys.h */
#define SYNCED_MAGIC 0x434C4B53u   /* "CLKS" */

/* Survives a software restart, as the system time does. */
static RTC_NOINIT_ATTR uint32_t s_synced;
static int16_t s_offset;
static uint8_t s_flags;
static int16_t s_saved_offset;   /* what NVS holds */
static uint8_t s_saved_flags;
static bool s_loaded;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static void load(void);

#if CONFIG_MUSE_PHONE_TIME
/* WiFi setup reboots. A setup that skips WiFi can carry on in this boot.
 * Only the app task consumes a phone sample, never writing flash from
 * NimBLE. The RTC counter spans both boots. */
#define PHONE_SAMPLE 0x43545331u
#define SAMPLE_LIFETIME_US 300000000LL
typedef struct {
    uint32_t mark;
    int16_t minutes;
    uint8_t has_offset;
    int64_t local_s;
    int64_t rtc_us;
} phone_time_t;
static RTC_NOINIT_ATTR phone_time_t s_phone;
static bool s_paired;
static bool s_has_offset;
static bool s_offset_stored;
static int64_t s_utc_origin_us;   /* UTC at this boot's monotonic zero, for display only */
static int64_t s_local_origin_us; /* calendar only, pending a nearby UTC sample */
static int64_t s_local_until_us;

void muse_clock_phone_offset(const uint8_t value[2])
{
    /* Bluetooth Local Time Information: standard offset and DST, both
     * measured in quarters of an hour. Unknown is different from UTC. */
    int base = (int8_t)value[0], dst = value[1];
    if (base < -48 || base > 56 || base + dst > 56) return;
    if (dst != 0 && dst != 2 && dst != 4 && dst != 8) return;
    int64_t rtc = esp_rtc_get_time_us();
    portENTER_CRITICAL(&s_mux);
    s_phone.minutes = (base + dst) * 15;
    s_phone.has_offset = true;
    s_phone.rtc_us = rtc;
    s_phone.mark = PHONE_SAMPLE;
    portEXIT_CRITICAL(&s_mux);
}

void muse_clock_phone_local(const uint8_t value[10])
{
    /* Current Time carries the local calendar. Convert its fields without
     * changing TZ. No century exception occurs in the supported interval. */
    int year = value[0] + value[1] * 256, month = value[2], day = value[3];
    if (year < 2024 || year > 2099 || month < 1 || month > 12 || day < 1 ||
        value[4] > 23 || value[5] > 59 || value[6] > 59) return;
    static const int lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = year % 4 == 0;
    if (day > lengths[month - 1] + (month == 2 && leap)) return;
    int days = (year - 1970) * 365 + (year - 1969) / 4 + day - 1;
    for (int m = 1; m < month; m++) days += lengths[m - 1] + (m == 2 && leap);
    if (value[7] && value[7] != (days + 3) % 7 + 1) return;
    int64_t rtc = esp_rtc_get_time_us();
    portENTER_CRITICAL(&s_mux);
    s_phone.local_s = (int64_t)days * 86400 + value[4] * 3600 + value[5] * 60 + value[6];
    s_phone.rtc_us = rtc;
    s_phone.mark = PHONE_SAMPLE;
    portEXIT_CRITICAL(&s_mux);
}

/* Local changes are explicit. A flash error never turns into a pairing error. */
bool muse_clock_save_offset(int minutes)
{
    if (minutes < -720 || minutes > 840) return false;
    portENTER_CRITICAL(&s_mux);
    bool allowed = s_paired && s_synced != SYNCED_MAGIC;
    bool saved = s_offset_stored && minutes == s_saved_offset;
    portEXIT_CRITICAL(&s_mux);
    if (!allowed) return false;
    if (!saved) {
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
        bool ok = nvs_set_i16(h, MUSE_CLOCK_KEY_OFFSET, minutes) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
        if (!ok) return false;
    }
    portENTER_CRITICAL(&s_mux);
    s_offset = s_saved_offset = minutes;
    s_has_offset = s_offset_stored = true;
    s_local_origin_us = 0;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

bool muse_clock_phone_pending(void)
{
    portENTER_CRITICAL(&s_mux);
    bool pending = s_phone.mark == PHONE_SAMPLE;
    portEXIT_CRITICAL(&s_mux);
    return pending;
}

static bool fresh_sample(phone_time_t sample, int64_t rtc)
{
    return sample.mark == PHONE_SAMPLE && sample.rtc_us >= 0 && sample.rtc_us <= rtc &&
           rtc - sample.rtc_us <= SAMPLE_LIFETIME_US;
}

void muse_clock_mark_paired(void)
{
    portENTER_CRITICAL(&s_mux);
    s_paired = true;
    portEXIT_CRITICAL(&s_mux);
}

bool muse_clock_checkpoint_phone(void)
{
    portENTER_CRITICAL(&s_mux);
    phone_time_t sample = s_phone;
    portEXIT_CRITICAL(&s_mux);
    if (!sample.has_offset || !fresh_sample(sample, esp_rtc_get_time_us())) return false;

    /* Setup has committed. Leave the RTC sample intact for the calendar
     * and for a second attempt at boot if the flash write fails. */
    muse_clock_mark_paired();
    muse_clock_save_offset(sample.minutes);
    return true;
}

static void consume_phone_time(bool paired, bool boot)
{
    load();
    /* The two reads may straddle an app tick. Keep the first offset for
     * the calendar callback, but never reuse a sample across owners. */
    portENTER_CRITICAL(&s_mux);
    phone_time_t sample = s_phone;
    if (boot || sample.local_s) memset(&s_phone, 0, sizeof(s_phone));
    else s_phone.mark = 0;
    s_paired = paired;
    portEXIT_CRITICAL(&s_mux);
    /* Sample both clocks before a potentially slow flash write. */
    int64_t rtc = esp_rtc_get_time_us();
    int64_t now = esp_timer_get_time();
    if (!paired || (boot && esp_reset_reason() != ESP_RST_SW) || !fresh_sample(sample, rtc)) return;
    if (sample.has_offset && !muse_clock_save_offset(sample.minutes)) {
        /* Keep a good reading for this boot even when storage is full. */
        portENTER_CRITICAL(&s_mux);
        if (s_synced != SYNCED_MAGIC) {
            s_offset = sample.minutes;
            s_has_offset = true;
        }
        portEXIT_CRITICAL(&s_mux);
    }
    if (sample.local_s >= 1704067200 && sample.local_s <= UINT32_MAX) {
        int64_t elapsed = rtc - sample.rtc_us;
        int64_t local = sample.local_s * 1000000 + elapsed - now;
        portENTER_CRITICAL(&s_mux);
        if (sample.has_offset && s_has_offset) {
            s_utc_origin_us = local - (int64_t)sample.minutes * 60000000;
        } else {
            s_local_origin_us = local;
            s_local_until_us = now + SAMPLE_LIFETIME_US - elapsed;
        }
        portEXIT_CRITICAL(&s_mux);
    }
}

void muse_clock_resume(bool paired)
{
    consume_phone_time(paired, true);
}

void muse_clock_apply_phone(void)
{
    consume_phone_time(true, false);
}

void muse_clock_network_time(int64_t utc_s, int64_t received_us)
{
    if (utc_s < 1704067200 || utc_s > UINT32_MAX || received_us < 0) return;
    int64_t origin = utc_s * 1000000 - received_us;
    portENTER_CRITICAL(&s_mux);
    if (s_paired) {
        s_utc_origin_us = origin;
        /* Calendar alone is only an estimate. Never overwrite a known
         * offset or persist the estimate across boots. */
        if (!s_has_offset && s_local_origin_us && received_us <= s_local_until_us) {
            const int64_t quarter_us = 900000000;
            int64_t delta = s_local_origin_us - origin;
            int64_t q = (delta + (delta < 0 ? -quarter_us : quarter_us) / 2) / quarter_us;
            int64_t error = delta - q * quarter_us;
            if (q >= -48 && q <= 56 && error >= -45000000 && error <= 45000000) {
                s_offset = q * 15;
                s_has_offset = true;
            }
        }
        s_local_origin_us = 0;
    }
    portEXIT_CRITICAL(&s_mux);
}

bool muse_clock_preview(int64_t *utc_s, int *offset_min, bool *stored)
{
    portENTER_CRITICAL(&s_mux);
    int64_t origin = s_utc_origin_us;
    bool valid = s_paired && origin && s_synced != SYNCED_MAGIC;
    *offset_min = s_has_offset ? s_offset : INT_MIN;
    if (stored) *stored = s_has_offset && s_offset_stored && s_offset == s_saved_offset;
    portEXIT_CRITICAL(&s_mux);
    if (valid) *utc_s = (origin + esp_timer_get_time()) / 1000000;
    return valid;
}
#endif

static void load(void)
{
    if (s_loaded) {
        return;
    }
    s_loaded = true;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        int16_t off;
        uint8_t fl;
        if (nvs_get_i16(h, MUSE_CLOCK_KEY_OFFSET, &off) == ESP_OK) {
            s_offset = s_saved_offset = off;
#if CONFIG_MUSE_PHONE_TIME
            s_has_offset = s_offset_stored = off >= -720 && off <= 840;
#endif
        }
        if (nvs_get_u8(h, "flags", &fl) == ESP_OK) {
            s_flags = s_saved_flags = fl;
        }
        nvs_close(h);
    }
}

void muse_clock_set(int64_t unix_ms, bool has_offset, int16_t offset_min, bool has_flags, uint8_t flags, bool store)
{
    load();
    struct timeval tv = { .tv_sec = (time_t)(unix_ms / 1000), .tv_usec = (suseconds_t)((unix_ms % 1000) * 1000) };
    if (tv.tv_usec < 0) {
        tv.tv_sec -= 1;
        tv.tv_usec += 1000000;
    }
    settimeofday(&tv, NULL);
    portENTER_CRITICAL(&s_mux);
    if (has_offset) {
        s_offset = offset_min;
    }
    if (has_flags) {
        s_flags = flags;
    }
    bool first = s_synced != SYNCED_MAGIC;
    s_synced = SYNCED_MAGIC;
    int16_t off = s_offset;
    uint8_t fl = s_flags;
    bool write_offset = off != s_saved_offset;
    bool write_flags = fl != s_saved_flags;
#if CONFIG_MUSE_PHONE_TIME
    /* Explicit UTC is not an absent offset. A flags-only update must not
     * persist an inferred offset or turn an unknown offset into UTC. */
    write_offset = has_offset && (write_offset || !s_offset_stored);
#endif
    portEXIT_CRITICAL(&s_mux);
    if (store && (write_offset || write_flags)) {
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            bool ok = (!write_offset || nvs_set_i16(h, MUSE_CLOCK_KEY_OFFSET, off) == ESP_OK)
                && (!write_flags || nvs_set_u8(h, "flags", fl) == ESP_OK);
            if (ok && nvs_commit(h) == ESP_OK) {
                portENTER_CRITICAL(&s_mux);
                if (write_offset) {
                    s_saved_offset = off;
#if CONFIG_MUSE_PHONE_TIME
                    s_offset_stored = true;
#endif
                }
                s_saved_flags = fl;
                portEXIT_CRITICAL(&s_mux);
            }
            nvs_close(h);
        }
    }
    ESP_LOGI(TAG, "set from the phone%s: UTC offset %+d min, %s clock%s", first ? " (first since power-on)" : "",
             off, fl & 1 ? "24-hour" : "12-hour", store ? "" : " (not stored: no token proof)");
}

void muse_clock_forget_owner(void)
{
    load();
    portENTER_CRITICAL(&s_mux);
    s_offset = 0;
    s_flags = 0;
    s_saved_offset = 0;   /* what NVS holds once its records are erased: the next owner's are stored, any value */
    s_saved_flags = 0;
#if CONFIG_MUSE_PHONE_TIME
    s_paired = s_has_offset = s_offset_stored = false;
    s_utc_origin_us = s_local_origin_us = 0;
    s_synced = 0;
    memset(&s_phone, 0, sizeof(s_phone));
#endif
    portEXIT_CRITICAL(&s_mux);
}

void muse_clock_get(int64_t *unix_ms, int16_t *offset_min, uint8_t *flags)
{
    load();
    struct timeval tv;
    gettimeofday(&tv, NULL);
    *unix_ms = s_synced == SYNCED_MAGIC ? (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000 : INT64_MIN;
    *offset_min = s_offset;
    *flags = s_flags;
}

bool muse_clock_local(struct tm *out)
{
    int64_t ms;
    int16_t off;
    uint8_t fl;
    muse_clock_get(&ms, &off, &fl);
    if (ms == INT64_MIN) {
#if CONFIG_MUSE_PHONE_TIME
        int64_t utc;
        int minutes;
        if (muse_clock_preview(&utc, &minutes, NULL) && minutes != INT_MIN) {
            time_t local = (time_t)utc + minutes * 60;
            return gmtime_r(&local, out) != NULL;
        }
        /* Current Time alone is already a local calendar. A gadget
         * without WiFi can show it without inventing a UTC offset. */
        portENTER_CRITICAL(&s_mux);
        int64_t civil = s_paired && !s_utc_origin_us ? s_local_origin_us : 0;
        portEXIT_CRITICAL(&s_mux);
        if (civil) {
            time_t local = (civil + esp_timer_get_time()) / 1000000;
            return gmtime_r(&local, out) != NULL;
        }
#endif
        return false;
    }
    time_t t = (time_t)(ms / 1000) + (time_t)off * 60;
    gmtime_r(&t, out);
    return true;
}

bool muse_clock_24h(void)
{
    load();
    return s_flags & 1;
}
