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

#ifdef __cplusplus
extern "C" {
#endif

/*
 * camera.capture's photo into Muse's files (POST /fs/upload over Link's session; AGENTS.md, "Requests to Muse's VM
 * from your code"), whichever board took it. A link.result payload reaches Muse as text only, so a photo's base64 is
 * just characters to it, while it can open an image in its files. The Beken SDK's camera.capture does the same
 * (beken/components/aitoy_camera).
 */

#define CAMERA_UPLOAD_PATH_CAP 160

typedef struct {
    char path[CAMERA_UPLOAD_PATH_CAP];  /* where the photo is, relative to Muse's files */
    int width, height;                  /* 0 if the JPEG doesn't say; these and bytes also if it wasn't saved */
    size_t bytes;
    const char *error;                  /* why it wasn't saved; NULL if it was */
    char http[16];                      /* error's text when that's Muse's HTTP status */
} camera_upload_t;

/* Saves a base64 JPEG on session (noise_ctrl_session_live_of() the command's generation), so it only ever goes to the
 * Muse that asked. Blocks up to CAMERA_UPLOAD_MS; never call it on the session's task. One at a time: camera.capture
 * answers busy while one runs. */
#define CAMERA_UPLOAD_MS 40000
bool camera_upload(uint32_t session, const char *jpeg_base64, camera_upload_t *out);

#ifdef __cplusplus
}
#endif
