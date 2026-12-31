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

#define PAM_OTA_MANIFEST_URL \
    "https://github.com/utsavdotpro/muse-gadget-sdk/releases/latest/download/pam-puck-manifest.json"
#define PAM_OTA_ALLOWED_URL_PREFIX \
    "https://github.com/utsavdotpro/muse-gadget-sdk/releases/"
#define PAM_OTA_MANIFEST_MAX_BYTES 4096u
#define PAM_OTA_MAX_SLOT_BYTES (4u * 1024u * 1024u)
#define PAM_OTA_MIN_IMAGE_BYTES 256u
#define PAM_OTA_VERSION_MAX 32u
#define PAM_OTA_BOARD_MAX 65u
#define PAM_OTA_GIT_SHA_MAX 41u
#define PAM_OTA_FILE_MAX 96u
#define PAM_OTA_URL_MAX 512u

typedef struct {
    int schema;
    char board[PAM_OTA_BOARD_MAX];
    char version[PAM_OTA_VERSION_MAX];
    char git_sha[PAM_OTA_GIT_SHA_MAX];
    char file[PAM_OTA_FILE_MAX];
    char url[PAM_OTA_URL_MAX];
    uint8_t sha256[32];
    char sha256_hex[65];
    size_t size;
} pam_ota_manifest_t;

/* True if `url` is strictly HTTPS on github.com under
 * /utsavdotpro/muse-gadget-sdk/releases/ with no userinfo, query, fragment,
 * backslash, control/whitespace characters, or ".." traversal segment. */
bool pam_ota_url_allowed(const char *url);

/* Parses a 64-character hex string into 32 bytes. Rejects any other length
 * or non-hex character. */
bool pam_ota_parse_sha256(const char *hex, uint8_t out[32]);

/* Strict semantic-version precedence: only numeric MAJOR.MINOR.PATCH decides.
 * Build metadata (`+g<sha>`, `.dirty`; cmake/version.cmake) is ignored, and
 * equal numbers are not newer whatever the strings differ in, so a clean
 * release X.Y.Z and its dev builds never offer each other as an update.
 * Placeholder 999.0.0 (before version.txt held a real release) accepts any
 * candidate that is not also 999.0.0. */
bool pam_ota_version_is_newer(const char *cand, const char *cur);

/* Strictly parses and validates a manifest v1 JSON document.
 * Rejects oversized/empty/truncated input, embedded NULs, trailing garbage,
 * duplicate keys, wrong schema, board mismatch, disallowed URL, file/URL
 * filename mismatch, invalid sha256, and out-of-range size.
 * On failure, writes a concise human-readable reason into `err` (if provided). */
bool pam_ota_parse_manifest(const char *json, size_t len,
                            const char *expected_board,
                            size_t max_slot_size,
                            pam_ota_manifest_t *out,
                            char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif
