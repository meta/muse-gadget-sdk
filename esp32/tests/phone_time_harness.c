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

/* The real display clock with a controllable RTC, flash and system clock. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#define CONFIG_MUSE_PHONE_TIME 1
#define ESP_RST_SW 3
#define ESP_OK 0
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define ESP_LOGI(tag, fmt, first, ...) ((void)(tag), (void)(first))
#define RTC_NOINIT_ATTR
#define portMUX_TYPE int
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
typedef int nvs_handle_t;

static int reset_reason = ESP_RST_SW;
static int64_t rtc_us, uptime_us;
static int writes;
static bool fail_write, fail_commit, stored, pending;
static int16_t saved, staged;
static int64_t commit_delay_us;
static struct timeval system_clock;

static int esp_reset_reason(void) { return reset_reason; }
static uint64_t esp_rtc_get_time_us(void) { return rtc_us; }
static int64_t esp_timer_get_time(void) { return uptime_us; }
static int nvs_open(const char *ns, int mode, int *h) { *h = mode; return ESP_OK; }
static void nvs_close(int h) { pending = false; }
static int nvs_get_u8(int h, const char *key, uint8_t *v) { return 1; }
static int nvs_set_u8(int h, const char *key, uint8_t v) { return ESP_OK; }
static int nvs_get_i16(int h, const char *key, int16_t *v)
{
    if (!stored) return 1;
    *v = saved;
    return ESP_OK;
}
static int nvs_set_i16(int h, const char *key, int16_t v)
{
    if (fail_write) return 1;
    staged = v;
    pending = true;
    return ESP_OK;
}
static int nvs_commit(int h)
{
    rtc_us += commit_delay_us;
    uptime_us += commit_delay_us;
    if (fail_commit) return 1;
    writes++;
    if (pending) {
        saved = staged;
        stored = true;
    }
    return ESP_OK;
}
#define settimeofday(value, zone) ((void)(system_clock = *(value)))
#define gettimeofday(value, zone) ((void)(*(value) = system_clock))
#include "muse_clock.c"

static const int64_t utc = 1798819734; /* 2027/01/01 16:08:54 UTC */
static const uint8_t winter[] = {236, 0};
static const uint8_t calendar[] = {235, 7, 1, 1, 11, 8, 54, 5, 0, 0};

static void reset(void)
{
    muse_clock_forget_owner();
    s_loaded = false;
    rtc_us = uptime_us = 0;
    reset_reason = ESP_RST_SW;
    writes = 0;
    stored = fail_write = fail_commit = pending = false;
    commit_delay_us = 0;
    memset(&system_clock, 0, sizeof(system_clock));
}

static void expect(int hour, int minute)
{
    struct tm now;
    bool valid = muse_clock_local(&now);
    assert(valid == (hour >= 0));
    if (valid) assert(now.tm_hour == hour && now.tm_min == minute);
}

static void test_before_restart(void)
{
    reset();
    muse_clock_resume(false);
    assert(!muse_clock_checkpoint_phone());
    muse_clock_phone_offset(winter);
    assert(muse_clock_checkpoint_phone() && stored && saved == -300);
    /* Power cut: only flash survives, then the VM list supplies UTC. */
    muse_clock_forget_owner();
    s_loaded = false;
    reset_reason = 0;
    muse_clock_resume(true);
    expect(-1, 0);
    muse_clock_network_time(utc, 0);
    expect(11, 8);

    for (int fail = 0; fail <= 1; fail++) {
        reset();
        muse_clock_phone_offset(winter);
        fail_commit = fail;
        assert(muse_clock_checkpoint_phone());
        assert(stored == !fail);
        /* A later calendar still reaches the next boot, which retries a failed commit. */
        muse_clock_phone_local(calendar);
        fail_commit = false;
        s_loaded = false;
        muse_clock_resume(true);
        expect(11, 8);
        assert(saved == -300 && writes == 1);
    }

    reset();
    muse_clock_phone_local(calendar);
    assert(!muse_clock_checkpoint_phone() && !stored);
    muse_clock_phone_offset(winter);
    muse_clock_forget_owner();
    assert(!muse_clock_checkpoint_phone() && !stored);
    muse_clock_phone_offset(winter);
    rtc_us = 300000001;
    assert(!muse_clock_checkpoint_phone() && !stored);

    reset();
    muse_clock_set(utc * 1000, true, 0, false, 0, true);
    muse_clock_phone_offset(winter);
    muse_clock_checkpoint_phone();
    assert(stored && saved == 0 && writes == 1);
    expect(16, 8);
}

static void test_manual_storage(void)
{
    reset();
    muse_clock_set(utc * 1000, true, 0, false, 0, true);
    muse_clock_set(utc * 1000, true, 0, false, 0, true);
    assert(stored && saved == 0 && writes == 1);
    fail_write = true;
    muse_clock_set(utc * 1000, true, 345, false, 0, true);
    assert(saved == 0);
    fail_write = false;
    muse_clock_set(utc * 1000, true, 345, false, 0, true);
    assert(saved == 345);

    reset();
    muse_clock_set(utc * 1000, false, 0, true, 1, true);
    assert(!stored && writes == 1);
}

static void test_sample_boundaries(void)
{
    reset();
    muse_clock_phone_offset(winter);
    muse_clock_phone_local(calendar);
    rtc_us = 5999999;
    commit_delay_us = 10000;
    muse_clock_resume(true);
    expect(11, 9);

    for (int sign = -1; sign <= 1; sign += 2) {
        for (int extra = 0; extra <= 1; extra++) {
            reset();
            muse_clock_phone_local(calendar);
            rtc_us = uptime_us = 1000000 + sign * extra;
            muse_clock_resume(true);
            muse_clock_network_time(utc - 18000 + 1 - sign * 45, uptime_us);
            struct tm now;
            assert(muse_clock_local(&now) == !extra);
            assert(!stored);
        }
    }
    const int64_t ages[] = {300000000, 300000001, -1};
    for (int i = 0; i < 3; i++) {
        reset();
        rtc_us = 100;
        muse_clock_phone_offset(winter);
        rtc_us += ages[i];
        muse_clock_resume(true);
        muse_clock_network_time(utc, 0);
        expect(i == 0 ? 11 : -1, 8);
        assert(stored == (i == 0));
    }
}

static void test_setup_without_restart(void)
{
    /* No time service and WiFi skipped. A later network sample must
     * enable the Display controls without a restart or another pairing. */
    reset();
    muse_clock_resume(false);
    int64_t sample;
    int minutes;
    muse_clock_network_time(utc, 0);
    assert(!muse_clock_preview(&sample, &minutes, NULL));
    muse_clock_mark_paired();
    assert(!muse_clock_phone_pending() && !writes);
    assert(!muse_clock_preview(&sample, &minutes, NULL));
    muse_clock_network_time(utc, 0);
    assert(muse_clock_preview(&sample, &minutes, NULL) && sample == utc && minutes == INT_MIN);
    expect(-1, 0);
    assert(muse_clock_save_offset(345) && writes == 1);
    expect(21, 53);
    muse_clock_forget_owner();
    assert(!muse_clock_preview(&sample, &minutes, NULL));

    reset();
    reset_reason = 0;
    muse_clock_resume(false);
    assert(!muse_clock_phone_pending());
    muse_clock_phone_offset(winter);
    muse_clock_mark_paired();
    assert(muse_clock_phone_pending() && !writes);
    muse_clock_apply_phone();
    assert(stored && saved == -300 && writes == 1 && !muse_clock_phone_pending());
    expect(-1, 0);
    /* The calendar can arrive on either side of a heartbeat. */
    muse_clock_phone_local(calendar);
    rtc_us = uptime_us = 10000000;
    muse_clock_apply_phone();
    expect(11, 9);
    assert(writes == 1 && !muse_clock_phone_pending());
    muse_clock_forget_owner();
    expect(-1, 0);

    reset();
    muse_clock_resume(false);
    muse_clock_phone_local(calendar);
    muse_clock_apply_phone();
    expect(11, 8);
    uptime_us = 120000000;
    expect(11, 10);
    assert(!stored && !writes);
    muse_clock_forget_owner();
    expect(-1, 0);

    reset();
    reset_reason = 0;
    muse_clock_resume(false);
    muse_clock_phone_offset(winter);
    muse_clock_phone_local(calendar);
    muse_clock_apply_phone();
    expect(11, 8);
    assert(stored && saved == -300 && writes == 1);
    muse_clock_set(utc * 1000, true, 345, true, 1, true);
    muse_clock_phone_offset(winter);
    muse_clock_phone_local(calendar);
    muse_clock_apply_phone();
    expect(21, 53);
    assert(saved == 345 && muse_clock_24h());
    muse_clock_phone_offset(winter);
    muse_clock_forget_owner();
    assert(!muse_clock_phone_pending());
}

int main(void)
{
    test_before_restart();
    test_manual_storage();
    test_sample_boundaries();
    test_setup_without_restart();

    reset();
    stored = true;
    saved = 345;
    fail_commit = true;
    muse_clock_phone_offset(winter);
    muse_clock_resume(true);
    muse_clock_network_time(utc, 0);
    expect(11, 8);
    int64_t sample;
    int minutes;
    bool durable;
    assert(muse_clock_preview(&sample, &minutes, &durable));
    assert(!durable && minutes == -300 && saved == 345);
    fail_commit = false;
    assert(muse_clock_save_offset(minutes));
    assert(muse_clock_preview(&sample, &minutes, &durable) && durable && saved == -300);

    reset();
    muse_clock_phone_offset(winter);
    muse_clock_phone_local(calendar);
    assert(!writes);
    rtc_us = 10000000;
    muse_clock_resume(true);
    expect(11, 9);
    assert(stored && saved == -300 && writes == 1 && !system_clock.tv_sec);
    uptime_us = 120000000;
    expect(11, 11);
    muse_clock_network_time(utc, uptime_us);
    expect(11, 8);
    assert(muse_clock_save_offset(-300) && writes == 1);
    assert(muse_clock_save_offset(-240) && writes == 2);
    expect(12, 8);
    fail_write = true;
    assert(!muse_clock_save_offset(-300));
    expect(12, 8);
    muse_clock_forget_owner();
    muse_clock_network_time(utc, 0);
    expect(-1, 0);
    assert(!muse_clock_save_offset(0));

    reset();
    muse_clock_resume(true);
    muse_clock_network_time(utc, 0);
    expect(-1, 0);
    assert(!muse_clock_save_offset(-721) && !muse_clock_save_offset(841));
    assert(muse_clock_save_offset(-1) && saved == -1);
    expect(16, 7);
    assert(muse_clock_save_offset(13) && saved == 13);
    expect(16, 21);
    assert(muse_clock_save_offset(0) && stored);
    expect(16, 8);
    muse_clock_set(utc * 1000, true, 345, true, 1, true);
    muse_clock_network_time(utc + 3600, 0);
    expect(21, 53);
    assert(muse_clock_24h());

    reset();
    muse_clock_phone_offset((uint8_t[]){0, 0});
    muse_clock_resume(true);
    assert(stored && !saved);
    expect(-1, 0);
    muse_clock_network_time(utc, 0);
    expect(16, 8);

    reset();
    stored = true;
    saved = 345;
    reset_reason = 0;
    muse_clock_resume(true);
    expect(-1, 0);
    muse_clock_network_time(utc, 0);
    expect(21, 53);

    reset();
    muse_clock_phone_offset((uint8_t[]){42, 2});
    muse_clock_resume(true);
    muse_clock_network_time(utc, 0);
    expect(3, 8);
    assert(saved == 660);

    reset();
    muse_clock_phone_local(calendar);
    rtc_us = 10000000;
    muse_clock_resume(true);
    expect(11, 9);
    assert(!stored && !writes);
    muse_clock_network_time(utc + 10, 0);
    expect(11, 9);
    assert(!writes);

    reset();
    fail_write = true;
    muse_clock_phone_offset(winter);
    muse_clock_phone_local(calendar);
    muse_clock_resume(true);
    expect(11, 8);
    assert(!writes);

    for (int i = 0; i < 7; i++) {
        reset();
        muse_clock_phone_offset((uint8_t[]){128, 0});
        muse_clock_phone_offset((uint8_t[]){236, 255});
        muse_clock_phone_offset((uint8_t[]){56, 4});
        if (i == 0) muse_clock_phone_local((uint8_t[]){235, 7, 2, 29, 11, 8, 54, 0, 0, 0});
        else muse_clock_phone_local(calendar);
        if (i == 1) reset_reason = 0;
        if (i == 2) rtc_us = 301000000;
        if (i == 3 || i == 4) muse_clock_phone_offset(winter);
        if (i == 4) muse_clock_forget_owner();
        muse_clock_resume(i != 3);
        if (i == 5) uptime_us = 301000000;
        muse_clock_network_time(utc + uptime_us / 1000000 + (i == 6 ? 46 : 0), uptime_us);
        expect(-1, 0);
        assert(!writes);
    }
    return 0;
}
