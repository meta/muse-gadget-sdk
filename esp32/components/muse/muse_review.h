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
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MUSE_REVIEW_HISTORY_MAX 10
#define MUSE_REVIEW_ENTRY_CAP   (4 * 1024)   /* 4096 bytes incl. NUL per turn entry */
#define MUSE_REVIEW_CAP         MUSE_REVIEW_ENTRY_CAP

/* A bounded RAM history survives the chat turn ending (newest-first, FIFO eviction). */
esp_err_t muse_review_init(void);
/* A new identity for each chat turn, typed or spoken. Replies stored under
 * one identity are joined in the newest entry; a new identity pushes on top
 * and evicts the oldest once MUSE_REVIEW_HISTORY_MAX entries are held. */
uint32_t muse_review_turn(void);
void muse_review_store(uint32_t turn, const char *text);
/* Report unavailable capture without discarding earlier answers. */
void muse_review_unavailable(void);
/* As store, with truncation already detected by the receiver. */
void muse_review_store_complete(uint32_t turn, const char *text, bool shortened);
/* As store_complete, naming the reply's message (its id) so muse_review_drop() can take it back. */
void muse_review_store_reply(uint32_t turn, const char *message, const char *text, bool shortened);
/* Takes back the reply kept for message from any history entry (leaving empty
 * entries removed and others in order). */
void muse_review_drop(const char *message);
typedef struct {
    uint32_t revision; /* content only: Watcher paging never changes it */
    uint32_t epoch;    /* changes when the kept replies are forgotten (muse_review_forget()): a copy from before is gone */
    uint32_t withdrawn; /* changes when a reply stored is taken back (muse_review_drop()): a copy from before may hold it */
    uint32_t turn;     /* identity of the turn owning the stored reply (muse_review_turn()), 0 when unavailable */
    uint32_t length;   /* stored UTF-8 byte length (strlen) of the reply text, 0 when unavailable */
    bool available, failed, shortened;
} muse_review_snapshot_t;
/* Copy a stable snapshot of the newest reply without opening or changing Watcher review.
 * out may be NULL to poll metadata. Call from tasks, never interrupt handlers. */
void muse_review_snapshot(char *out, size_t cap, muse_review_snapshot_t *snapshot);

typedef struct {
    char *text;       /* caller-supplied buffer of cap bytes */
    size_t cap;
    size_t len;       /* bytes written, excluding terminating NUL */
    bool shortened;
} muse_review_history_entry_t;

/* Copy up to max_entries newest-first into entries[i].text (each capped by
 * entries[i].cap). entries may be NULL or max_entries 0 to poll metadata.
 * out_count (if non-NULL) receives the number of copied entries (or total
 * stored when entries is NULL / max_entries is 0). Call from tasks only. */
void muse_review_history_snapshot(muse_review_history_entry_t *entries,
                                  size_t max_entries,
                                  size_t *out_count,
                                  muse_review_snapshot_t *snapshot);
bool muse_review_step(int direction);
void muse_review_close(void);
/* The account changed (muse_account_forget()): the reply kept goes, and a turn handed out before this never stores
 * one, so a late reply can't bring it back. */
void muse_review_forget(void);
bool muse_review_active(void);
/* Copies the selected page and returns its one-based position and total. */
bool muse_review_page(char *out, size_t cap, int *page, int *pages);

/* The screen's copy of the review page, apart from the live caption. */
typedef struct {
    uint32_t version;
    bool shown;
    bool stale;   /* set when the page layout changes: the page is wrapped again */
    int page, pages;
} muse_review_view_t;

/* While reviewing, true, with the page in out. *changed says whether the
 * label needs redrawing: a new page, or review just ended and the live
 * caption has to come back. out is only written when the page changes. */
bool muse_review_frame(muse_review_view_t *view, char *out, size_t cap, bool *changed);

#ifdef __cplusplus
}
#endif
