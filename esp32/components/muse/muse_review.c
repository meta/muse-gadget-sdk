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

#include "muse_review.h"

#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "muse_chat_priv.h"
#include "muse_text.h"

#define REVIEW_ENTRY_CAP MUSE_REVIEW_ENTRY_CAP
#define REVIEW_HISTORY_MAX MUSE_REVIEW_HISTORY_MAX
#define REVIEW_PARTS 8
#define REVIEW_MSG_ID_CAP 80

typedef struct {
    char message[REVIEW_MSG_ID_CAP];
    uint16_t from, to;
    bool shortened;   /* the text was cut short here (a reply stored after that keeps nothing, and says nothing) */
} part_t;

typedef struct {
    uint32_t turn;
    uint16_t len;
    uint8_t slot;
    uint8_t nparts;
    bool shortened;
} entry_t;

/* Single fixed-size PSRAM slab holding all reply texts and message-id tracking
 * so internal RAM stays minimal (~100 B of statics). */
typedef struct {
    char texts[REVIEW_HISTORY_MAX][REVIEW_ENTRY_CAP];
    part_t parts[REVIEW_HISTORY_MAX][REVIEW_PARTS];
    char replaced[REVIEW_PARTS][REVIEW_MSG_ID_CAP];
    char copied[REVIEW_HISTORY_MAX * REVIEW_PARTS][REVIEW_MSG_ID_CAP];
} review_store_t;

static SemaphoreHandle_t s_lock;
static review_store_t *s_store;
static entry_t s_entries[REVIEW_HISTORY_MAX]; /* index 0 = newest */
static int s_count;
static uint32_t s_next_turn, s_version;
static uint32_t s_first_turn;   /* the first turn whose reply may still be stored (muse_review_forget()) */
static bool s_active, s_failed;
static uint32_t s_content_version;
static uint32_t s_withdrawn;   /* muse_review_drop()s so far */
static int s_nreplaced;
static int s_ncopied;
static int s_page, s_pages;   /* s_pages: 0 until the newest text is paged */

static void reset_slots(void)
{
    for (int i = 0; i < REVIEW_HISTORY_MAX; i++) {
        s_entries[i] = (entry_t){ .slot = (uint8_t)i };
    }
    s_count = 0;
}

static char *entry_text(int idx)
{
    return s_store->texts[s_entries[idx].slot];
}

static part_t *entry_parts(int idx)
{
    return s_store->parts[s_entries[idx].slot];
}

static void record_copied_entry(int idx)
{
    const part_t *parts = entry_parts(idx);
    for (int i = 0; i < s_entries[idx].nparts && s_ncopied < REVIEW_HISTORY_MAX * REVIEW_PARTS; i++) {
        strlcpy(s_store->copied[s_ncopied++], parts[i].message, REVIEW_MSG_ID_CAP);
    }
}

esp_err_t muse_review_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock) reset_slots();
    }
    return s_lock ? ESP_OK : ESP_ERR_NO_MEM;
}

uint32_t muse_review_turn(void)
{
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t turn = ++s_next_turn;
    xSemaphoreGive(s_lock);
    return turn;
}

void muse_review_store(uint32_t turn, const char *text)
{
    muse_review_store_complete(turn, text, false);
}

void muse_review_store_complete(uint32_t turn, const char *text, bool shortened)
{
    muse_review_store_reply(turn, NULL, text, shortened);
}

void muse_review_store_reply(uint32_t turn, const char *message, const char *text, bool shortened)
{
    if (!s_lock || !text || !text[0]) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if ((int32_t)(turn - s_first_turn) < 0) {   /* a turn handed out before the account changed: never stored */
        xSemaphoreGive(s_lock);
        return;
    }
    if (!s_store) {
        s_store = heap_caps_malloc(sizeof(*s_store), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_store) {
            memset(s_store, 0, sizeof(*s_store));
            reset_slots();
        }
    }
    s_failed = !s_store;
#ifdef ESP_PLATFORM
    if (s_failed) ESP_LOGW("muse_review", "reply storage allocation failed");
#endif
    if (s_store) {
        s_content_version++;
        bool fresh = !s_count || turn != s_entries[0].turn;
        s_version++;
        if (fresh) {
            uint8_t slot;
            if (s_count == REVIEW_HISTORY_MAX) {
                /* Evict oldest (bottom) entry; keep its message IDs in replaced[]. */
                int oldest = REVIEW_HISTORY_MAX - 1;
                const part_t *old_parts = entry_parts(oldest);
                s_nreplaced = s_entries[oldest].nparts;
                for (int i = 0; i < s_nreplaced; i++) {
                    strlcpy(s_store->replaced[i], old_parts[i].message, REVIEW_MSG_ID_CAP);
                }
                slot = s_entries[oldest].slot;
                memmove(&s_entries[1], &s_entries[0], (size_t)(REVIEW_HISTORY_MAX - 1) * sizeof(entry_t));
            } else {
                slot = s_entries[s_count].slot;
                if (s_count > 0) memmove(&s_entries[1], &s_entries[0], (size_t)s_count * sizeof(entry_t));
                s_count++;
            }
            s_entries[0] = (entry_t){ .turn = turn, .slot = slot, .nparts = 0, .shortened = false };
            memset(s_store->texts[slot], 0, REVIEW_ENTRY_CAP);
            memset(s_store->parts[slot], 0, sizeof(part_t) * REVIEW_PARTS);
            s_active = false;
            s_page = 0;
        }
        entry_t *cur = &s_entries[0];
        char *buf = entry_text(0);
        size_t from = strlen(buf);
        bool cut = !cur->shortened;   /* whether this store can be the one cut short */
        if (!fresh && buf[0] && !cur->shortened) {
            strlcat(buf, "\n\n", REVIEW_ENTRY_CAP);
        }
        if (!cur->shortened) {
            size_t used = strlen(buf);
            if (strlen(text) >= REVIEW_ENTRY_CAP - used) shortened = true;
            strlcat(buf, text, REVIEW_ENTRY_CAP);
        }
        cur->shortened |= shortened;
        s_pages = 0;   /* steps before the next paging aren't clamped to the old count */
        /* Truncation must not leave half a UTF-8 character at the end. */
        size_t len = strlen(buf);
        if (len) {
            size_t at = len - 1;
            while (at && ((unsigned char)buf[at] & 0xc0) == 0x80) at--;
            unsigned char lead = (unsigned char)buf[at];
            size_t need = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
            if (len - at < need) {
                buf[at] = '\0';
                len = at;
            }
        }
        cur->len = (uint16_t)len;
        if (message && message[0] && cur->nparts < REVIEW_PARTS) {
            part_t *part = &entry_parts(0)[cur->nparts++];
            strlcpy(part->message, message, REVIEW_MSG_ID_CAP);
            part->from = (uint16_t)from;
            part->to = (uint16_t)len;
            part->shortened = cut && cur->shortened;
        }
    }
    xSemaphoreGive(s_lock);
}

void muse_review_drop(const char *message)
{
    if (!s_lock || !message || !message[0]) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_store) {
        xSemaphoreGive(s_lock);
        return;
    }
    bool held = false;   /* not kept any more, or in a copy shown: reload */
    for (int i = 0; i < s_nreplaced; i++) {
        if (!strcmp(s_store->replaced[i], message)) {
            s_store->replaced[i][0] = '\0';
            held = true;
        }
    }
    for (int i = 0; i < s_ncopied; i++) {
        if (!strcmp(s_store->copied[i], message)) {
            s_store->copied[i][0] = '\0';
            held = true;
        }
    }
    bool changed = false;
    for (int idx = s_count - 1; idx >= 0; idx--) {
        entry_t *e = &s_entries[idx];
        char *buf = entry_text(idx);
        part_t *parts = entry_parts(idx);
        bool entry_changed = false;
        for (int i = 0; i < e->nparts; i++) {
            if (strcmp(parts[i].message, message)) continue;
            bool shortened = parts[i].shortened;
            size_t len = strlen(buf), from = parts[i].from, to = parts[i].to;
            if (from > to || to > len) break;
            if (!from && i + 1 < e->nparts && !strncmp(buf + to, "\n\n", 2)) to += 2;   /* first: the next one's break goes */
            memmove(buf + from, buf + to, len - to + 1);
            size_t cut = to - from;
            e->len = (uint16_t)(len - cut);
            for (int j = i + 1; j < e->nparts; j++) {
                parts[j - 1] = parts[j];
                parts[j - 1].from = parts[j].from >= cut ? (uint16_t)(parts[j].from - cut) : 0;
                parts[j - 1].to = (uint16_t)(parts[j].to >= cut ? parts[j].to - cut : 0);
            }
            e->nparts--;
            if (shortened) {
                /* The reply cut short gone, and nothing stored after it missing: the rest is whole again. */
                bool still = false;
                for (int j = 0; j < e->nparts; j++) still |= parts[j].shortened;
                e->shortened = still;
            }
            entry_changed = true;
            changed = true;
            i--;   /* re-check current index in case duplicate message id exists in this entry */
        }
        if (entry_changed) {
            if (!buf[0]) {
                /* Entry left empty disappears from history; others keep order. */
                uint8_t freed_slot = e->slot;
                memset(s_store->texts[freed_slot], 0, REVIEW_ENTRY_CAP);
                memset(s_store->parts[freed_slot], 0, sizeof(part_t) * REVIEW_PARTS);
                if (idx < s_count - 1) {
                    memmove(&s_entries[idx], &s_entries[idx + 1], (size_t)(s_count - 1 - idx) * sizeof(entry_t));
                }
                s_count--;
                s_entries[s_count] = (entry_t){ .slot = freed_slot };
            }
            if (idx == 0) {
                s_pages = 0;
                if (!s_count) {
                    s_active = false;
                    s_page = 0;
                }
            }
        }
    }
    if (held || changed) s_withdrawn++;
    if (changed) {
        s_content_version++;
        s_version++;
    }
    xSemaphoreGive(s_lock);
}

void muse_review_forget(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_store) memset(s_store, 0, sizeof(*s_store));
    reset_slots();
    s_active = s_failed = false;
    s_page = s_pages = s_ncopied = s_nreplaced = 0;
    s_content_version++;
    s_version++;
    s_first_turn = s_next_turn + 1;
    xSemaphoreGive(s_lock);
}

void muse_review_unavailable(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_failed = true;
    xSemaphoreGive(s_lock);
}

void muse_review_snapshot(char *out, size_t cap, muse_review_snapshot_t *snapshot)
{
    *snapshot = (muse_review_snapshot_t){0};
    if (out && cap) out[0] = '\0';
    if (!s_lock) { snapshot->failed = true; return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snapshot->revision = s_content_version;
    snapshot->epoch = s_first_turn;
    snapshot->withdrawn = s_withdrawn;
    snapshot->available = s_store && s_count > 0 && entry_text(0)[0] != '\0';
    snapshot->turn = snapshot->available ? s_entries[0].turn : 0;
    snapshot->length = snapshot->available ? s_entries[0].len : 0;
    snapshot->failed = s_failed;
    snapshot->shortened = snapshot->available && s_entries[0].shortened;
    if (out && cap && snapshot->available) {
        strlcpy(out, entry_text(0), cap);
        s_ncopied = 0;
        record_copied_entry(0);
    }
    xSemaphoreGive(s_lock);
}

void muse_review_history_snapshot(muse_review_history_entry_t *entries,
                                  size_t max_entries,
                                  size_t *out_count,
                                  muse_review_snapshot_t *snapshot)
{
    *snapshot = (muse_review_snapshot_t){0};
    if (out_count) *out_count = 0;
    if (!s_lock) { snapshot->failed = true; return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snapshot->revision = s_content_version;
    snapshot->epoch = s_first_turn;
    snapshot->withdrawn = s_withdrawn;
    snapshot->available = s_store && s_count > 0 && entry_text(0)[0] != '\0';
    snapshot->turn = snapshot->available ? s_entries[0].turn : 0;
    snapshot->length = snapshot->available ? s_entries[0].len : 0;
    snapshot->failed = s_failed;
    snapshot->shortened = snapshot->available && s_entries[0].shortened;
    if (!entries || !max_entries) {
        if (out_count) *out_count = snapshot->available ? (size_t)s_count : 0;
        xSemaphoreGive(s_lock);
        return;
    }
    size_t n = 0;
    if (snapshot->available) {
        size_t limit = (size_t)s_count < max_entries ? (size_t)s_count : max_entries;
        s_ncopied = 0;
        for (size_t i = 0; i < limit; i++) {
            entries[i].len = 0;
            entries[i].shortened = s_entries[i].shortened;
            if (entries[i].text && entries[i].cap) {
                entries[i].len = strlcpy(entries[i].text, entry_text((int)i), entries[i].cap);
                if (entries[i].len >= entries[i].cap) entries[i].len = entries[i].cap - 1;
            }
            record_copied_entry((int)i);
            n++;
        }
    }
    if (out_count) *out_count = n;
    xSemaphoreGive(s_lock);
}

bool muse_review_step(int direction)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool have = s_store && s_count > 0 && entry_text(0)[0] != '\0';
    if (have) {
        s_version++;
        if (!s_active) {
            s_active = true;
            s_page = 0;
        } else {
            s_page += direction;
            if (s_page < 0) s_page = 0;
            if (s_pages && s_page >= s_pages) s_page = s_pages - 1;
        }
    }
    xSemaphoreGive(s_lock);
    return have;
}

void muse_review_close(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_active) s_version++;
    s_active = false;
    xSemaphoreGive(s_lock);
}

bool muse_review_active(void)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool active = s_active;
    xSemaphoreGive(s_lock);
    return active;
}

bool muse_review_page(char *out, size_t cap, int *page, int *pages)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool active = s_active && s_store && s_count > 0 && entry_text(0)[0] != '\0';
    if (active) {
        s_pages = muse_chat_caption_page(entry_text(0), s_page, out, cap);
        if (s_pages) muse_text_to_caption(out, cap);
        if (!s_pages) {
            s_active = active = false;
            s_version++;
        } else {
            if (s_page >= s_pages) s_page = s_pages - 1;
            *page = s_page + 1;
            *pages = s_pages;
        }
    }
    xSemaphoreGive(s_lock);
    return active;
}

bool muse_review_frame(muse_review_view_t *view, char *out, size_t cap, bool *changed)
{
    *changed = false;
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool active = s_active && s_store && s_count > 0 && entry_text(0)[0] != '\0';
    uint32_t version = s_version;
    xSemaphoreGive(s_lock);
    if (active && (!view->shown || view->stale || view->version != version)) {
        /* Another store or step in between moves the version again: the next frame catches it. */
        view->version = version;
        view->stale = false;
        active = muse_review_page(out, cap, &view->page, &view->pages);
        *changed = active;
    }
    if (active != view->shown) {
        view->shown = active;
        *changed = true;
    }
    return active;
}
