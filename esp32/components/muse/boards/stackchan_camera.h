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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "camera.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The sensor's frame, and the other size a photo can have: half of it each way. */
#define STACKCHAN_CAMERA_W 640
#define STACKCHAN_CAMERA_H 480
/* The JPEG has to fit in this, as on the other camera boards: a 380 KB one, about 510 KB as base64, made Muse time
 * out. */
#define STACKCHAN_CAMERA_JPEG_MAX (150 * 1024)
/* How long the photo stays on the screen, unless a tap (or a talk) takes it off sooner. */
#define STACKCHAN_CAMERA_SHOW_MS 10000

/* Registers the CoreS3's GC0308 as the camera; the board's init. The sensor stays in reset until a capture. */
void stackchan_camera_register(void);

/* The owner's photos: a job takes stackchan_camera_epoch() as it starts, and stackchan_camera_revoke() (an owner
 * change, any task) ends every job of an older one: its take stops before the sensor starts or at its next frame
 * (ESP_ERR_NOT_ALLOWED), its preview doesn't show or comes down. */
uint32_t stackchan_camera_epoch(void);
void stackchan_camera_revoke(void);
/* One photo of width x height: 640x480, or 320x240 (the full frame halved each way), for a job of epoch. Shows the
 * camera notice (TAKING A PHOTO, the screen lit) before the sensor powers up, and takes none without it
 * (ESP_ERR_NOT_ALLOWED). The frame holds the JPEG until camera_release(); ESP_ERR_INVALID_ARG for another size,
 * else camera_capture()'s and the backend's errors. Never on the session task. */
esp_err_t stackchan_camera_take(int width, int height, uint32_t epoch, camera_frame_t *frame);
/* The JPEG quality the frame was encoded at, the highest that kept it within STACKCHAN_CAMERA_JPEG_MAX. */
int stackchan_camera_quality(const camera_frame_t *frame);
/* Shows the frame (taken above) over everything but the mic ring and turn dot, scaled to the screen, for
 * STACKCHAN_CAMERA_SHOW_MS or until a tap or a talk, then what was under it; anything drawn meanwhile wipes it
 * first (muse_ui_image_preview). Not under an app or during a call, nor once epoch is revoked: false. */
bool stackchan_camera_show(const camera_frame_t *frame, uint32_t epoch);
/* What failed, in words for Muse. */
const char *stackchan_camera_error(esp_err_t err);
/* esp_video's first start failed, a stream wouldn't stop, or the sensor wasn't put back into reset: the camera stays
 * off until a restart (its notice stays up only when the reset line wouldn't go low). */
bool stackchan_camera_stuck(void);
/* The board's power-off, before it stops the screen: no photo from then until a restart (one under way ends at
 * its next frame), whether or not the power goes. Any task. */
void stackchan_camera_off(void);

/* The head kept still (board_m5stack_stackchan.c's motion task sends no new posture goal) while on: the camera sets
 * it before the notice until its frame is kept or the capture fails. On returns once the motion task has seen it, or
 * after a bounded wait; stackchan_motion_still() says whether it has (or there's no motion task, or it's stopped for
 * a power-off): no frame counts before. */
void stackchan_motion_hold(bool on);
bool stackchan_motion_still(void);

#ifdef __cplusplus
}
#endif
