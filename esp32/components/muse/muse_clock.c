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
#include "sdkconfig.h"

#include <stdatomic.h>
#include <string.h>
#include <sys/time.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#if CONFIG_MUSE_PAM_SNTP_SYNC
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#endif

static const char *TAG = "muse_clock";

#define NVS_NS MUSE_CLOCK_NS   /* muse_owner_keys.h */
#define SYNCED_MAGIC 0x434C4B53u   /* "CLKS" */
#define CLOCK_VALID_AFTER_MS 1704067200000LL   /* 2024-01-01 UTC */

/* Survives a software restart, as the system time does. */
static RTC_NOINIT_ATTR uint32_t s_synced;
static int16_t s_offset;
static uint8_t s_flags;
static int16_t s_saved_offset;   /* what NVS holds */
static uint8_t s_saved_flags;
static bool s_has_explicit_offset;
static bool s_loaded;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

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
            s_has_explicit_offset = true;
        }
        if (nvs_get_u8(h, "flags", &fl) == ESP_OK) {
            s_flags = s_saved_flags = fl;
        }
        nvs_close(h);
    }
}

static void clock_set_inner(int64_t unix_ms, bool has_offset, int16_t offset_min,
                            bool has_flags, uint8_t flags, bool store, bool explicit_offset,
                            const char *source)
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
        if (explicit_offset) {
            s_has_explicit_offset = true;
        }
    }
    if (has_flags) {
        s_flags = flags;
    }
    bool first = s_synced != SYNCED_MAGIC;
    s_synced = SYNCED_MAGIC;
    int16_t off = s_offset;
    uint8_t fl = s_flags;
    portEXIT_CRITICAL(&s_mux);
    if (store && (off != s_saved_offset || fl != s_saved_flags)) {
        /* Only when they change: no flash write on every connection. */
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_i16(h, MUSE_CLOCK_KEY_OFFSET, off);
            nvs_set_u8(h, "flags", fl);
            if (nvs_commit(h) == ESP_OK) {
                s_saved_offset = off;
                s_saved_flags = fl;
            }
            nvs_close(h);
        }
    }
    ESP_LOGI(TAG, "set from %s%s: UTC offset %+d min, %s clock%s", source,
             first ? " (first since power-on)" : "", off,
             fl & 1 ? "24-hour" : "12-hour", store ? "" : " (not stored)");
}

void muse_clock_set(int64_t unix_ms, bool has_offset, int16_t offset_min, bool has_flags, uint8_t flags, bool store)
{
    clock_set_inner(unix_ms, has_offset, offset_min, has_flags, flags, store, has_offset,
                    "the phone");
}

void muse_clock_forget_owner(void)
{
    load();
    portENTER_CRITICAL(&s_mux);
    s_offset = 0;
    s_flags = 0;
    s_has_explicit_offset = false;
    s_saved_offset = 0;   /* what NVS holds once its records are erased: the next owner's are stored, any value */
    s_saved_flags = 0;
    portEXIT_CRITICAL(&s_mux);
}

#if CONFIG_MUSE_PAM_SNTP_SYNC
#define SNTP_RETRY_INITIAL_US (5LL * 1000000LL)
#define SNTP_RETRY_MAX_US (60LL * 1000000LL)

static bool s_sntp_started;
static bool s_sntp_external;
static bool s_wifi_was_connected;
static int64_t s_sntp_retry_us;
static int64_t s_sntp_backoff_us = SNTP_RETRY_INITIAL_US;
static atomic_int_least64_t s_sntp_pending_ms;

static bool clock_sntp_valid_ms(int64_t unix_ms)
{
    return unix_ms >= CLOCK_VALID_AFTER_MS;
}

static bool clock_sntp_should_apply_default(bool has_explicit_offset)
{
    return !has_explicit_offset;
}

static void on_sntp_sync(struct timeval *tv)
{
    if (!tv) {
        return;
    }
    int64_t unix_ms = (int64_t)tv->tv_sec * 1000 + tv->tv_usec / 1000;
    if (clock_sntp_valid_ms(unix_ms)) {
        atomic_store(&s_sntp_pending_ms, unix_ms);
    }
}

static void sntp_start(int64_t now_us)
{
    if (s_sntp_started) {
        return;
    }
    if (esp_sntp_enabled()) {
        /* Another module started ESP-NETIF SNTP first; follow the wall clock
         * without replacing its callback. */
        s_sntp_started = true;
        s_sntp_external = true;
        ESP_LOGI(TAG, "SNTP already running: following system clock");
        return;
    }
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        2, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com"));
    cfg.wait_for_sync = false;
    cfg.sync_cb = on_sntp_sync;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) {
        s_sntp_retry_us = now_us + s_sntp_backoff_us;
        if (s_sntp_backoff_us < SNTP_RETRY_MAX_US) {
            s_sntp_backoff_us *= 2;
            if (s_sntp_backoff_us > SNTP_RETRY_MAX_US) {
                s_sntp_backoff_us = SNTP_RETRY_MAX_US;
            }
        }
        ESP_LOGW(TAG, "SNTP init failed: %s (retry in %llds)", esp_err_to_name(err),
                 (long long)((s_sntp_retry_us - now_us) / 1000000LL));
        return;
    }
    s_sntp_started = true;
    s_sntp_external = false;
    s_sntp_backoff_us = SNTP_RETRY_INITIAL_US;
    ESP_LOGI(TAG, "SNTP started: pool.ntp.org, time.google.com (default UTC%+d min)",
             CONFIG_MUSE_PAM_CLOCK_UTC_OFFSET_MIN);
}

static bool apply_sntp_ms(int64_t unix_ms)
{
    if (!clock_sntp_valid_ms(unix_ms)) {
        return false;
    }
    load();
    portENTER_CRITICAL(&s_mux);
    bool explicit_off = s_has_explicit_offset;
    portEXIT_CRITICAL(&s_mux);
    bool apply_default = clock_sntp_should_apply_default(explicit_off);
    /* Do not persist the fallback profile offset as a phone-saved NVS value. */
    clock_set_inner(unix_ms, apply_default, (int16_t)CONFIG_MUSE_PAM_CLOCK_UTC_OFFSET_MIN,
                    false, 0, false, false, "SNTP");
    return true;
}

bool muse_clock_sntp_drain(void)
{
    int64_t pending = atomic_exchange(&s_sntp_pending_ms, 0);
    if (pending > 0) {
        return apply_sntp_ms(pending);
    }
    if (s_sntp_external && s_synced != SYNCED_MAGIC) {
        struct timeval tv;
        if (gettimeofday(&tv, NULL) == 0) {
            int64_t now_ms = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
            if (clock_sntp_valid_ms(now_ms)) {
                return apply_sntp_ms(now_ms);
            }
        }
    }
    return false;
}

bool muse_clock_sntp_tick(bool wifi_connected)
{
    int64_t now_us = esp_timer_get_time();
    if (wifi_connected && !s_wifi_was_connected) {
        s_wifi_was_connected = true;
        if (s_sntp_started && !s_sntp_external) {
            (void)esp_sntp_restart();
            ESP_LOGI(TAG, "SNTP restart on Wi-Fi reconnect");
        } else if (!s_sntp_started && now_us >= s_sntp_retry_us) {
            sntp_start(now_us);
        }
    } else if (!wifi_connected) {
        s_wifi_was_connected = false;
    } else if (!s_sntp_started && now_us >= s_sntp_retry_us) {
        sntp_start(now_us);
    }
    return muse_clock_sntp_drain();
}
#endif

void muse_clock_get(int64_t *unix_ms, int16_t *offset_min, uint8_t *flags)
{
    load();
    if (unix_ms) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        *unix_ms = s_synced == SYNCED_MAGIC ? (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000 : INT64_MIN;
    }
    if (offset_min) {
        *offset_min = s_offset;
    }
    if (flags) {
        *flags = s_flags;
    }
}

bool muse_clock_local(struct tm *out)
{
    int64_t ms;
    int16_t off;
    uint8_t fl;
    muse_clock_get(&ms, &off, &fl);
    if (ms == INT64_MIN) {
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
