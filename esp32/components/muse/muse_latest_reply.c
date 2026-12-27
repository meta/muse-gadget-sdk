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

#include "muse_latest_reply.h"
#include "muse_theme_lvgl.h"

#include <string.h>
#if LV_USE_SNAPSHOT
#include <stdatomic.h>
#endif

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "muse_lang.h"
#include "muse_reply_pop.h"
#include "muse_review.h"
#include "muse_text.h"
#include "muse_ui.h"

/* Full-screen round-safe geometry for 466x466 (R = 233). */
#define REPLY_TITLE_Y       44
#define REPLY_SCROLL_W      330
#define REPLY_SCROLL_H      296
#define REPLY_SCROLL_Y      82
#define REPLY_SCROLL_PAD    4
#define REPLY_LABEL_W       (REPLY_SCROLL_W - 2 * REPLY_SCROLL_PAD - 4) /* 318: 4 px clear of 2 px scrollbar */
#define REPLY_PILL_Y        386 /* bottom y=426: 4 px clear of page dots at y=430..438 */
#define REPLY_PILL_H        40
#define REPLY_PILL_R        (REPLY_PILL_H / 2)
#define REPLY_PILL_GAP      8
#define REPLY_DONE_ALONE_W  120
#define REPLY_NEW_W         152
#define REPLY_DONE_SBS_W    86
/* Side-by-side total = 152 + 8 + 86 = 246 px, centred on x=233 (x=110..356). */
#define REPLY_NEW_OFFSET_X  (-((REPLY_NEW_W + REPLY_PILL_GAP + REPLY_DONE_SBS_W) / 2 - REPLY_NEW_W / 2))
#define REPLY_DONE_OFFSET_X ((REPLY_NEW_W + REPLY_PILL_GAP + REPLY_DONE_SBS_W) / 2 - REPLY_DONE_SBS_W / 2)
#define REPLY_PROBE_CAP     512
#define REPLY_DIVIDER_H     1
#define REPLY_DIVIDER_GAP   12
#define REPLY_DISPLAY_BYTES (MUSE_REVIEW_HISTORY_MAX * MUSE_REVIEW_ENTRY_CAP)

static lv_obj_t *s_tile, *s_scroll, *s_label, *s_new, *s_done;
static lv_obj_t *s_labels[MUSE_REVIEW_HISTORY_MAX];
static lv_obj_t *s_dividers[MUSE_REVIEW_HISTORY_MAX - 1];
static char *s_display;
static size_t s_shown_count;
static bool s_visible;
static bool s_new_shown;
static uint32_t s_revision;
static uint32_t s_epoch;     /* the account the copy shown is from (muse_review_snapshot_t.epoch) */
static uint32_t s_withdrawn; /* muse_review_snapshot_t.withdrawn when the copy shown was taken */
static uint32_t s_turn;      /* muse_review_snapshot_t.turn of the copy shown */
static muse_reply_pop_state_t s_pop_state;
static bool s_poll_init;
static uint32_t s_poll_rev, s_poll_epoch, s_poll_withdrawn;
static muse_latest_reply_font_t s_font_for;
/* One Montserrat 18 copy per history entry so each label keeps its own
 * caption fallback chain simultaneously. */
static lv_font_t s_body_fonts[MUSE_REVIEW_HISTORY_MAX];

static const lv_font_t *body_font(size_t slot, const char *text)
{
    lv_font_t *font = &s_body_fonts[slot];
    *font = lv_font_montserrat_18;
    const lv_font_t *fallback = s_font_for ? s_font_for(text) : NULL;
    if (fallback && fallback->get_glyph_dsc == lv_font_montserrat_18.get_glyph_dsc) {
        fallback = fallback->fallback;
    }
    font->fallback = (fallback && fallback != &lv_font_montserrat_18) ? fallback : NULL;
    return font;
}
#if LV_USE_SNAPSHOT
static atomic_int s_bench_action;
bool muse_latest_reply_bench(const char *command)
{
    int action = !strcmp(command, "ui=reply") ? 1
        : !strcmp(command, "ui.reply=down") ? 2
        : !strcmp(command, "ui.reply=new") ? 3
        : !strcmp(command, "ui.reply=test-long") ? 4
        : !strcmp(command, "ui.reply=end") ? 5
        : !strcmp(command, "ui.reply=test-history") ? 6 : 0;
    if (action) atomic_store(&s_bench_action, action);
    return action != 0;
}
#endif

/* Mark truncation in the display copy without growing its fixed entry buffer. */
static void prepare_display_cap(char *text, size_t cap, bool shortened)
{
    muse_text_strip_markdown(text, 0);
    muse_text_to_caption(text, cap);
    if (!shortened || cap < 4) return;
    size_t end = strlen(text);
    if (end > cap - 4) {
        end = cap - 4; // three dots and the terminating NUL
        while (end && ((unsigned char)text[end] & 0xc0) == 0x80) end--;
    }
    memcpy(text + end, "...", 4);
}

static void prepare_display(char *text, bool shortened)
{
    prepare_display_cap(text, MUSE_REVIEW_ENTRY_CAP, shortened);
}

static void layout_pills(bool show_new)
{
    lv_obj_set_flag(s_new, LV_OBJ_FLAG_HIDDEN, !show_new);
    if (show_new) {
        lv_obj_set_size(s_new, REPLY_NEW_W, REPLY_PILL_H);
        lv_obj_align(s_new, LV_ALIGN_TOP_MID, REPLY_NEW_OFFSET_X, REPLY_PILL_Y);
        lv_obj_set_size(s_done, REPLY_DONE_SBS_W, REPLY_PILL_H);
        lv_obj_align(s_done, LV_ALIGN_TOP_MID, REPLY_DONE_OFFSET_X, REPLY_PILL_Y);
    } else {
        lv_obj_set_size(s_done, REPLY_DONE_ALONE_W, REPLY_PILL_H);
        lv_obj_align(s_done, LV_ALIGN_TOP_MID, 0, REPLY_PILL_Y);
    }
    s_new_shown = show_new;
}

static void set_new_pill_visible(bool show_new)
{
    if (show_new != s_new_shown) layout_pills(show_new);
}

/* Let LVGL measure the full history list and scroll to the newest entry. */
static void layout_reply(void)
{
    lv_obj_update_layout(s_scroll);
    lv_obj_scroll_to_y(s_scroll, 0, LV_ANIM_OFF);
}

static void record_poll(const muse_review_snapshot_t *snapshot)
{
    s_poll_init = true;
    s_poll_rev = snapshot->revision;
    s_poll_epoch = snapshot->epoch;
    s_poll_withdrawn = snapshot->withdrawn;
}

static bool ensure_display(void)
{
    if (s_display) return true;
    s_display = heap_caps_malloc(REPLY_DISPLAY_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_display) ESP_LOGW("latest_reply", "display snapshot allocation failed");
    return s_display != NULL;
}

static void hide_unused(size_t used)
{
    for (size_t i = used; i < MUSE_REVIEW_HISTORY_MAX; i++) {
        lv_label_set_text_static(s_labels[i], "");
        lv_obj_set_y(s_labels[i], 0);
        lv_obj_add_flag(s_labels[i], LV_OBJ_FLAG_HIDDEN);
    }
    size_t divs = used > 0 ? used - 1 : 0;
    for (size_t i = divs; i < MUSE_REVIEW_HISTORY_MAX - 1; i++) {
        lv_obj_set_y(s_dividers[i], 0);
        lv_obj_add_flag(s_dividers[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static void init_history_entries(muse_review_history_entry_t *entries)
{
    for (size_t i = 0; i < MUSE_REVIEW_HISTORY_MAX; i++) {
        entries[i] = (muse_review_history_entry_t){
            .text = s_display + i * MUSE_REVIEW_ENTRY_CAP,
            .cap = MUSE_REVIEW_ENTRY_CAP,
        };
    }
}

static void render_history_entries(muse_review_history_entry_t *entries, size_t count,
                                   size_t start_prepared)
{
    s_shown_count = count;
    int32_t y = 0;
    for (size_t i = 0; i < count; i++) {
        if (i >= start_prepared) {
            prepare_display(entries[i].text, entries[i].shortened);
        }
        lv_obj_t *lbl = s_labels[i];
        lv_obj_set_style_text_font(lbl, body_font(i, entries[i].text), 0);
        lv_obj_set_y(lbl, y);
        lv_obj_remove_flag(lbl, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_static(lbl, entries[i].text);
        lv_obj_update_layout(lbl);
        y += lv_obj_get_height(lbl);
        if (i + 1 < count) {
            lv_obj_t *div = s_dividers[i];
            lv_obj_set_y(div, y + REPLY_DIVIDER_GAP);
            lv_obj_remove_flag(div, LV_OBJ_FLAG_HIDDEN);
            y += REPLY_DIVIDER_GAP + REPLY_DIVIDER_H + REPLY_DIVIDER_GAP;
        }
    }
    hide_unused(count);
}

static void load_reply(void)
{
    if (!ensure_display()) {
        /* Leave an existing view intact; retry on the next visit. */
        hide_unused(1);
        s_shown_count = 0;
        const char *unavail = muse_lang_menu("Latest reply unavailable");
        lv_obj_set_style_text_font(s_label, body_font(0, unavail), 0);
        lv_obj_set_y(s_label, 0);
        lv_obj_remove_flag(s_label, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_label, unavail);
        set_new_pill_visible(false);
        layout_reply();
        return;
    }
    /* Clear hidden labels before zeroing the backing display buffer. */
    hide_unused(0);
    memset(s_display, 0, REPLY_DISPLAY_BYTES);
    muse_review_history_entry_t entries[MUSE_REVIEW_HISTORY_MAX];
    init_history_entries(entries);
    muse_review_snapshot_t snapshot;
    size_t count = 0;
    muse_review_history_snapshot(entries, MUSE_REVIEW_HISTORY_MAX, &count, &snapshot);
    s_revision = snapshot.revision;
    s_epoch = snapshot.epoch;
    s_withdrawn = snapshot.withdrawn;
    s_turn = snapshot.turn;
    record_poll(&snapshot);
    if (snapshot.available && count > 0) {
        prepare_display(entries[0].text, entries[0].shortened);
        if (strlen(entries[0].text) >= MUSE_FULLSCREEN_REPLY_MIN_CHARS) {
            muse_reply_pop_mark_seen(&s_pop_state, snapshot.turn, snapshot.epoch);
        }
        render_history_entries(entries, count, 1);
    } else {
        s_shown_count = 0;
        const char *none = muse_lang_menu(snapshot.failed ? "Latest reply unavailable" : "No reply yet");
        lv_obj_set_style_text_font(s_label, body_font(0, none), 0);
        lv_obj_set_y(s_label, 0);
        lv_obj_remove_flag(s_label, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_label, none);
        hide_unused(1);
    }
    set_new_pill_visible(false);
    layout_reply();
}

static void done_cb(lv_event_t *event)
{
    (void)event;
    if (s_revision && s_turn) {
        muse_reply_pop_mark_seen(&s_pop_state, s_turn, s_epoch);
    }
    muse_review_snapshot_t snapshot;
    muse_review_snapshot(NULL, 0, &snapshot);
    record_poll(&snapshot);
    if (snapshot.available) {
        muse_reply_pop_mark_seen(&s_pop_state, snapshot.turn, snapshot.epoch);
    }
    muse_ui_jump_face();
}

static void new_reply_cb(lv_event_t *event)
{
    (void)event;
    load_reply();
}

static lv_obj_t *make_entry_label(lv_obj_t *parent, size_t slot)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_width(lbl, REPLY_LABEL_W);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(lbl, body_font(slot, ""), 0);
    muse_theme_set_style_text_color(lbl, lv_color_hex(0xd8d2ff), 0);
    lv_obj_set_style_text_line_space(lbl, 6, 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    return lbl;
}

void muse_latest_reply_build(lv_obj_t *tileview, muse_latest_reply_font_t font_for)
{
    s_font_for = font_for;
    s_tile = lv_tileview_add_tile(tileview, 0, 0, LV_DIR_RIGHT);
    muse_theme_set_style_bg_color(s_tile, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_tile, LV_OPA_COVER, 0);
    lv_obj_set_scrollbar_mode(s_tile, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *title = lv_label_create(s_tile);
    lv_label_set_text(title, muse_lang_menu("LATEST REPLY"));
    lv_obj_set_style_text_font(title, muse_lang_label_font(lv_label_get_text(title), &lv_font_montserrat_18), 0);
    muse_theme_set_style_text_color(title, lv_color_hex(0x8b84a8), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, REPLY_TITLE_Y);

    s_scroll = lv_obj_create(s_tile);
    lv_obj_remove_style_all(s_scroll);
    lv_obj_set_size(s_scroll, REPLY_SCROLL_W, REPLY_SCROLL_H);
    lv_obj_align(s_scroll, LV_ALIGN_TOP_MID, 0, REPLY_SCROLL_Y);
    lv_obj_set_scroll_dir(s_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_scroll, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_remove_flag(s_scroll, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_style_pad_all(s_scroll, REPLY_SCROLL_PAD, 0);
    muse_theme_set_style_bg_color(s_scroll, lv_color_hex(0x8b84a8), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_scroll, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_scroll, 2, LV_PART_SCROLLBAR);

    s_labels[0] = make_entry_label(s_scroll, 0);
    s_label = s_labels[0];
    const char *none = muse_lang_menu("No reply yet");
    lv_obj_set_style_text_font(s_label, body_font(0, none), 0);
    lv_label_set_text(s_label, none);
    for (size_t i = 0; i < MUSE_REVIEW_HISTORY_MAX - 1; i++) {
        lv_obj_t *div = lv_obj_create(s_scroll);
        lv_obj_remove_style_all(div);
        lv_obj_set_size(div, REPLY_LABEL_W, REPLY_DIVIDER_H);
        muse_theme_set_style_bg_color(div, lv_color_hex(0x8b84a8), 0);
        lv_obj_set_style_bg_opa(div, LV_OPA_30, 0);
        lv_obj_remove_flag(div, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(div, LV_OBJ_FLAG_HIDDEN);
        s_dividers[i] = div;

        lv_obj_t *lbl = make_entry_label(s_scroll, i + 1);
        lv_label_set_text_static(lbl, "");
        lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
        s_labels[i + 1] = lbl;
    }
    s_new = lv_button_create(s_tile);
    lv_obj_set_size(s_new, REPLY_NEW_W, REPLY_PILL_H);
    lv_obj_align(s_new, LV_ALIGN_TOP_MID, REPLY_NEW_OFFSET_X, REPLY_PILL_Y);
    muse_theme_set_style_bg_color(s_new, lv_color_hex(0xa77dff), 0);
    lv_obj_set_style_radius(s_new, REPLY_PILL_R, 0);
    lv_obj_set_style_shadow_width(s_new, 0, 0);
    lv_obj_t *new_label = lv_label_create(s_new);
    lv_label_set_text(new_label, muse_lang_menu("New reply"));
    lv_obj_set_style_text_font(new_label, muse_lang_label_font(lv_label_get_text(new_label), muse_lang_montserrat(&lv_font_montserrat_20)), 0);
    lv_obj_align(new_label, LV_ALIGN_CENTER, -12, 0);
    lv_obj_t *arrow = lv_label_create(s_new);
    lv_label_set_text(arrow, LV_SYMBOL_DOWN);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_20, 0);
    lv_obj_align(arrow, LV_ALIGN_CENTER, 54, 0);
    lv_obj_add_event_cb(s_new, new_reply_cb, LV_EVENT_CLICKED, NULL);

    s_done = lv_button_create(s_tile);
    lv_obj_set_size(s_done, REPLY_DONE_ALONE_W, REPLY_PILL_H);
    lv_obj_align(s_done, LV_ALIGN_TOP_MID, 0, REPLY_PILL_Y);
    muse_theme_set_style_bg_color(s_done, lv_color_hex(0x2e2552), 0);
    lv_obj_set_style_radius(s_done, REPLY_PILL_R, 0);
    lv_obj_set_style_shadow_width(s_done, 0, 0);
    lv_obj_t *done_label = lv_label_create(s_done);
    lv_label_set_text(done_label, muse_lang_menu("Done"));
    lv_obj_set_style_text_font(done_label, muse_lang_label_font(lv_label_get_text(done_label), muse_lang_montserrat(&lv_font_montserrat_20)), 0);
    muse_theme_set_style_text_color(done_label, lv_color_hex(0xf2efff), 0);
    lv_obj_align(done_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_event_cb(s_done, done_cb, LV_EVENT_CLICKED, NULL);

    layout_pills(false);
}

lv_obj_t *muse_latest_reply_tile(void) { return s_tile; }

void muse_latest_reply_set_visible(bool visible)
{
    /* Returning is a reread: retain the shown list and its scroll position.
     * Newer content is offered by the button instead of replacing it. */
    if (visible && !s_visible) {
        muse_review_snapshot_t snapshot;
        muse_review_snapshot(NULL, 0, &snapshot);
        /* The kept replies forgotten (another account, muse_review_forget()) or withdrawn:
         * reload cleanly. */
        if (!s_display || !s_revision || snapshot.epoch != s_epoch || snapshot.withdrawn != s_withdrawn) load_reply();
    }
    s_visible = visible;
}

static void maybe_autopop(const muse_reply_pop_guards_t *guards)
{
    muse_review_snapshot_t snapshot;
    muse_review_snapshot(NULL, 0, &snapshot);
    if (s_poll_init && snapshot.revision == s_poll_rev &&
        snapshot.epoch == s_poll_epoch && snapshot.withdrawn == s_poll_withdrawn) {
        return; /* O(1) fast path: nothing changed */
    }
    record_poll(&snapshot);
    if (!guards || !snapshot.available) return;
    if (muse_reply_pop_is_seen(&s_pop_state, snapshot.turn, snapshot.epoch)) return;
    if (snapshot.length < MUSE_FULLSCREEN_REPLY_MIN_CHARS) return;

    size_t display_len = snapshot.length;
    if (snapshot.length < REPLY_PROBE_CAP) {
        char probe[REPLY_PROBE_CAP];
        muse_review_snapshot_t probed;
        muse_review_snapshot(probe, sizeof(probe), &probed);
        if (!probed.available) return;
        snapshot = probed;
        record_poll(&snapshot);
        prepare_display_cap(probe, sizeof(probe), snapshot.shortened);
        display_len = strlen(probe);
        if (display_len < MUSE_FULLSCREEN_REPLY_MIN_CHARS) {
            return; /* markdown stripped down to <= 90: stay on small overlay, keep turn armed */
        }
    }

    muse_reply_pop_input_t in = {
        .turn = snapshot.turn,
        .epoch = snapshot.epoch,
        .display_len = display_len,
        .available = snapshot.available,
    };
    if (!muse_reply_pop_should_open(&s_pop_state, &in, guards)) {
        ESP_LOGI("latest_reply", "pop blocked: turn=%lu rev=%lu len=%u g=%d%d%d%d%d",
                 (unsigned long)snapshot.turn, (unsigned long)snapshot.revision,
                 (unsigned)display_len,
                 guards->locked, guards->in_call, guards->holding, !guards->on_home, guards->asleep);
        return;
    }

    if (!s_tile || !lv_obj_get_parent(s_tile)) return;
    if (!ensure_display()) return;
    /* Clear hidden labels before zeroing the backing display buffer. */
    hide_unused(0);
    memset(s_display, 0, REPLY_DISPLAY_BYTES);
    muse_review_history_entry_t entries[MUSE_REVIEW_HISTORY_MAX];
    init_history_entries(entries);
    size_t count = 0;
    muse_review_history_snapshot(entries, MUSE_REVIEW_HISTORY_MAX, &count, &snapshot);
    record_poll(&snapshot);
    if (!snapshot.available || count == 0) {
        s_shown_count = 0;
        s_revision = 0;
        return;
    }
    prepare_display(entries[0].text, entries[0].shortened);
    display_len = strlen(entries[0].text);
    if (display_len < MUSE_FULLSCREEN_REPLY_MIN_CHARS) {
        /* Extreme edge case: raw length >= 512 stripped down to <= 90 display bytes. */
        s_shown_count = 0;
        s_revision = 0;
        return;
    }
    s_revision = snapshot.revision;
    s_epoch = snapshot.epoch;
    s_withdrawn = snapshot.withdrawn;
    s_turn = snapshot.turn;
    render_history_entries(entries, count, 1);
    set_new_pill_visible(false);
    layout_reply();
    lv_tileview_set_tile(lv_obj_get_parent(s_tile), s_tile, LV_ANIM_OFF);
    s_visible = true;
    ESP_LOGI("latest_reply", "auto-pop: turn=%lu rev=%lu len=%u",
             (unsigned long)snapshot.turn, (unsigned long)snapshot.revision,
             (unsigned)display_len);
}

void muse_latest_reply_tick_with_guards(const muse_reply_pop_guards_t *guards)
{
#if LV_USE_SNAPSHOT
    int action = atomic_exchange(&s_bench_action, 0);
    if (action && s_tile) {
        lv_tileview_set_tile(lv_obj_get_parent(s_tile), s_tile, LV_ANIM_OFF);
        if (action == 2) lv_obj_scroll_by(s_scroll, 0, -200, LV_ANIM_OFF);
        if (action == 4) {
            /* A synthetic oversized answer (truncates at MUSE_REVIEW_ENTRY_CAP). */
            uint32_t turn = muse_review_turn();
            char part[512];
            memset(part, 'a', sizeof(part) - 1);
            for (size_t i = 31; i < sizeof(part) - 1; i += 32) part[i] = '\n';
            part[sizeof(part) - 1] = '\0';
            for (unsigned i = 0; i < 80; i++) muse_review_store(turn, part);
        }
        if (action == 6) {
            /* Seed 10 synthetic turns for repeatable history checks. */
            static const char *const k_samples[MUSE_REVIEW_HISTORY_MAX] = {
                "Oldest reply in the ring. Short check.",
                "Second oldest reply: reminder set for 8 AM tomorrow.",
                "Third reply: Thai iced tea is around 180 calories.",
                "Fourth reply: flights to Chiang Mai start around 1,200 baht.",
                "Fifth reply: yes, the puck battery is healthy and charging normally.",
                "Sixth reply: summary ready — two tasks waiting, three finished today.",
                "Seventh reply: weather looks warm and mostly clear tonight, 26 C with light wind.",
                "Eighth reply: grocery list updated with coffee beans, oat milk, and bananas.",
                "Ninth reply: meeting moved to 3:30 PM Bangkok time on Thursday afternoon.",
                "Newest reply on top. Ten-turn history keeps the latest ten answers in order.",
            };
            for (size_t i = 0; i < MUSE_REVIEW_HISTORY_MAX; i++) {
                muse_review_store(muse_review_turn(), k_samples[i]);
            }
        }
        if (action == 3 || action == 4 || action == 6) new_reply_cb(NULL);
        if (action == 5) lv_obj_scroll_to_y(s_scroll, LV_COORD_MAX, LV_ANIM_OFF);
    }
#endif
    if (!s_visible) {
        maybe_autopop(guards);
        return;
    }
    muse_review_snapshot_t snapshot;
    muse_review_snapshot(NULL, 0, &snapshot);
    record_poll(&snapshot);
    if (snapshot.epoch != s_epoch || snapshot.withdrawn != s_withdrawn) {
        load_reply();   /* forgotten while shown, or a reply in it taken back */
        return;
    }
    set_new_pill_visible(snapshot.available && snapshot.revision != s_revision);
}

void muse_latest_reply_tick(void)
{
    muse_latest_reply_tick_with_guards(NULL);
}
