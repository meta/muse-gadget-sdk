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
#pragma once

/*
 * The gadget's wall clock, set by the phone (mgcommands.h, Clock: device
 * actions set_unix_time / get_unix_time). The time goes into the system clock
 * (it keeps counting across disconnects and software restarts); the phone's
 * UTC offset and 12/24-hour choice are kept for a clock on the face and
 * persist in NVS when the caller may store them.
 */

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* From the phone: unix_ms (UTC), and the offset / flags when it sent them.
 * store false: they apply in RAM only (an unproven central on a set-up gadget). */
void muse_clock_set(int64_t unix_ms, bool has_offset, int16_t offset_min, bool has_flags, uint8_t flags, bool store);
/* An owner change (main/app.c forget_owner_live(); main/owner_data.c erases the records): the live offset back to
 * UTC and the flags to their defaults, before anything could store them again. */
void muse_clock_forget_owner(void);
/* The time now (INT64_MIN: never set since power-on), the offset and flags. */
void muse_clock_get(int64_t *unix_ms, int16_t *offset_min, uint8_t *flags);
/* Local time for a face, from a local calendar or UTC with a known offset. */
bool muse_clock_local(struct tm *out);
/* A 24-hour clock (mg_clock_flag_24_hour). */
bool muse_clock_24h(void);

#if CONFIG_MUSE_PHONE_TIME
/* Only the phone whose Link setup committed. Both reads are optional. */
void muse_clock_phone_offset(const uint8_t value[2]);
void muse_clock_phone_local(const uint8_t value[10]);
void muse_clock_resume(bool paired);
/* Setup committed without a restart. The phone may never supply a sample. */
void muse_clock_mark_paired(void);
/* Only after setup commits, with the operation gate held until restart.
 * True once an offset was available, even if boot needs to retry the save. */
bool muse_clock_checkpoint_phone(void);
/* A setup that skips WiFi may keep running. Consume its sample from
 * the app task while holding the same operation gate as setup. */
bool muse_clock_phone_pending(void);
void muse_clock_apply_phone(void);
void muse_clock_network_time(int64_t utc_s, int64_t received_us);

/* The Display page previews a change without setting the system clock.
 * INT_MIN means no offset yet. Optional stored reports whether the current
 * offset will survive power loss. Save while holding the Link setup gate. */
bool muse_clock_preview(int64_t *utc_s, int *offset_min, bool *stored);
bool muse_clock_save_offset(int minutes);
#endif

#ifdef __cplusplus
}
#endif
