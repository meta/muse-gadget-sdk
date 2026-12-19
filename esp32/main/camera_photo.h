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
 * The Stack-Chan's camera commands (CONFIG_MUSE_STACKCHAN_CAMERA), from
 * on_ws_command(): camera.capture takes a photo (640x480, or 320x240 with
 * "resolution"), shows it, keeps it (photo_store.h), writes it to
 * camera/photo.jpg in the gadget's folder in Muse's files and returns it;
 * camera.last_photo returns the one kept. Each runs on the camera's worker, a
 * task made at the first and parked between them, one at a time: another
 * while one runs is refused as busy. The upload goes on the session the
 * command came on, or not at all.
 */

#include <stdbool.h>

#include "cJSON.h"
#include "noise_control.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The photo's file in Muse's files, under the gadget's folder. */
#define CAMERA_PHOTO_FILE "camera/photo.jpg"

/* camera.capture and camera.last_photo (on the session task): {"_async": true} once the worker has the job, else
 * the error result.
 * output_ok: camera output may still go to this connection (checked again before anything is sent). */
cJSON *camera_photo_capture(const cJSON *params, const char *request_id,
                            noise_ctrl_session_generation_t generation, bool (*output_ok)(void));
cJSON *camera_photo_last(const char *request_id, noise_ctrl_session_generation_t generation,
                         bool (*output_ok)(void));

/* An owner change (owner_data.c's forget), any task: no job starts from now, and one under way stops at its next
 * step: before the sensor is powered or out of reset and while it streams, before the photo is kept (and under the
 * store's lock), right before its upload opens, before and while its preview shows, and right before its result is
 * handed to the session (which then says the gadget is changing hands); the stored photo is wiped with the owner's
 * other data. An upload already opened goes on to the session it was bound to, and a reply already handed to the
 * session follows the link's result rules (on Wi-Fi, that session; on a BLE device session, one reopened under the
 * same pairing within 10 s can carry it): either may still reach the Muse that asked for it before the connection
 * closes, never another owner's. camera_photo_open: a first setup, once the old owner's data is marked
 * for its wipe; an owner's change opens again at the restart. */
void camera_photo_close(void);
void camera_photo_open(void);

#ifdef __cplusplus
}
#endif
