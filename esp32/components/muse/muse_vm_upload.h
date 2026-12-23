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
 * A file written whole into Muse's files: the gadget's POST /fs/upload over
 * Link's session (muse_link_req_*; esp32/AGENTS.md, Requests to Muse's VM from
 * your code), shared by the WebAssembly apps (state saves, app.put) and the
 * Stack-Chan's camera, so neither needs the other. Built when either is.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The gadget's folder in Muse's files, "workspace/gadgets/devices/<gadget>", <gadget> its BLE name
 * (CONFIG_HOMEHUB_BLE_NAME_PREFIX and _SUFFIX, then the last three bytes of its Wi-Fi MAC). */
const char *muse_vm_gadget_dir(void);

/* The multipart body: muse_vm_upload_type() picks a boundary and gives the request's Content-Type; the body is
 * upload_head() (the fields, the path one of them: home-relative, characters a multipart field takes as they are),
 * the file's bytes, then upload_tail(). Each writes at most cap bytes and returns its length, 0 if it didn't fit.
 * head needs strlen(path) + MUSE_VM_UPLOAD_HEAD_EXTRA bytes. */
#define MUSE_VM_BOUNDARY_CAP 32
#define MUSE_VM_UPLOAD_TYPE_CAP (MUSE_VM_BOUNDARY_CAP + 32)
#define MUSE_VM_UPLOAD_HEAD_EXTRA (4 * MUSE_VM_BOUNDARY_CAP + 320)
void muse_vm_upload_type(char *content_type, size_t cap, char *boundary, size_t boundary_cap);
size_t muse_vm_upload_head(char *out, size_t cap, const char *boundary, const char *path);
size_t muse_vm_upload_tail(char *out, size_t cap, const char *boundary);

/* Statuses an upload can end with besides HTTP's. */
#define MUSE_VM_UPLOAD_NOT_SENT 0       /* the session is down, or refused the request */
#define MUSE_VM_UPLOAD_DROPPED (-1)     /* the stream or the session ended first, or a 2xx came before the body's end */
#define MUSE_VM_UPLOAD_TIMEOUT (-3)
#define MUSE_VM_UPLOAD_NO_MEMORY (-5)
#define MUSE_VM_UPLOAD_BUSY (-6)        /* another upload is under way: none waits for another */

/* Writes len bytes as the file at path (home-relative), replacing one there and making its folders, and waits up
 * to timeout_ms for the answer: the HTTP status, or MUSE_VM_UPLOAD_*. The first bytes of the answer's body go in
 * reply (NUL-terminated; may be NULL). A 200 or 206 answer counts as answered at its end or once 1,024 bytes of it
 * have come. A 2xx seen before the request's last part was handed to the session isn't a success, and that last
 * part must be accepted; an answer that comes while it waits for room isn't ordered against it, and the session
 * doesn't say when queued bytes have gone out. A refusal can stop the body early.
 * One upload at a time; any task that may block, never the session's. */
int muse_vm_upload(const char *path, const uint8_t *data, size_t len, int timeout_ms, char *reply, size_t reply_cap);

/* Opens the request as muse_link_req_open() does (its arguments, its 0 for not sent): a caller's own opener, to keep
 * the upload on one session, say. Its body and cancel go through muse_link_req_send() and muse_link_req_cancel(). */
typedef int64_t (*muse_vm_open_fn)(void *arg, const char *verb, const char *route, const char *const *headers,
                                   bool end_body, void (*cb)(void *ctx, int status, const uint8_t *data, size_t len,
                                                             bool end),
                                   void *ctx);
/* muse_vm_upload(), the request opened by open(open_arg, ...). */
int muse_vm_upload_via(muse_vm_open_fn open, void *open_arg, const char *path, const uint8_t *data, size_t len,
                       int timeout_ms, char *reply, size_t reply_cap);

#ifdef __cplusplus
}
#endif
