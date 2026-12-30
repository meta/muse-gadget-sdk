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
#include "src/misc/lv_text_private.h"   /* use the same line breaks as lv_label */

#include <string.h>
#if LV_USE_SNAPSHOT
#include <stdatomic.h>
#endif

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "muse_lang.h"
#include "muse_review.h"
#include "muse_text.h"
#include "muse_ui.h"

static lv_obj_t *s_tile, *s_scroll, *s_label, *s_new, *s_previous_label;
static char *s_display, *s_previous_display;
static bool s_transition;
static bool s_visible;
static uint32_t s_revision;
static uint32_t s_epoch;   /* the account the copy shown is from (muse_review_snapshot_t.epoch) */
static uint32_t s_withdrawn;   /* muse_review_snapshot_t.withdrawn when the copy shown was taken */
static muse_latest_reply_font_t s_font_for;
#if LV_USE_SNAPSHOT
static atomic_int s_bench_action;
bool muse_latest_reply_bench(const char *command)
{
    int action = !strcmp(command, "ui=reply") ? 1
        : !strcmp(command, "ui.reply=down") ? 2
        : !strcmp(command, "ui.reply=new") ? 3
        : !strcmp(command, "ui.reply=test-long") ? 4
        : !strcmp(command, "ui.reply=end") ? 5 : 0;
    if (action) atomic_store(&s_bench_action, action);
    return action != 0;
}
#endif

/* Mark truncation in the display copy without growing its fixed buffer. */
static void prepare_display(char *text, size_t cap, bool shortened)
{
    muse_text_strip_markdown(text, 0);
    muse_text_to_caption(text, cap);
    if (!shortened) return;
    size_t end = strlen(text);
    if (end > cap - 4) {
        end = cap - 4; // three dots and the terminating NUL
        while (end && ((unsigned char)text[end] & 0xc0) == 0x80) end--;
    }
    memcpy(text + end, "...", 4);
}

/* Keep the main screen's caption font and let LVGL measure the full label. */
static void layout_reply(void)
{
    lv_obj_update_layout(s_scroll);
    lv_obj_scroll_to_y(s_scroll, 0, LV_ANIM_OFF);
}

static void load_reply(void)
{
    if (!s_display) {
        s_display = heap_caps_malloc(MUSE_REVIEW_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_display) {
            ESP_LOGW("latest_reply", "display snapshot allocation failed");
            /* Leave an existing view intact; retry on the next visit. */
            lv_label_set_text(s_label, muse_lang_menu("Latest reply unavailable"));
            layout_reply();
            return;
        }
    }
    muse_review_snapshot_t snapshot;
    memset(s_display, 0, MUSE_REVIEW_CAP);   /* nothing of an earlier copy stays past the new one */
    muse_review_snapshot(s_display, MUSE_REVIEW_CAP, &snapshot);
    s_revision = snapshot.revision;
    s_epoch = snapshot.epoch;
    s_withdrawn = snapshot.withdrawn;
    if (snapshot.available) {
        prepare_display(s_display, MUSE_REVIEW_CAP, snapshot.shortened);
        lv_obj_set_style_text_font(s_label, s_font_for(s_display), 0);
        lv_label_set_text_static(s_label, s_display);
    } else {
        const char *none = muse_lang_menu(snapshot.failed ? "Latest reply unavailable" : "No reply yet");
        lv_obj_set_style_text_font(s_label, s_font_for(none), 0);
        lv_label_set_text(s_label, none);
    }
    lv_obj_add_flag(s_new, LV_OBJ_FLAG_HIDDEN);
    layout_reply();
}

static void scroll_reply(void *object, int32_t value)
{
    lv_obj_scroll_to_y(object, value, LV_ANIM_OFF);
}

static void finish_transition(lv_anim_t *animation)
{
    (void)animation;
    if (s_previous_label) lv_obj_delete(s_previous_label);
    if (s_previous_display) heap_caps_free(s_previous_display);
    s_previous_label = NULL;
    s_previous_display = NULL;
    s_transition = false;
    lv_obj_update_layout(s_scroll);
    lv_obj_scroll_to_y(s_scroll, 0, LV_ANIM_OFF);
}

static void new_reply_cb(lv_event_t *event)
{
    (void)event;
    if (s_transition) return;
    char *incoming = heap_caps_malloc(MUSE_REVIEW_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!incoming) {
        ESP_LOGW("latest_reply", "new reply snapshot allocation failed");
        return; // keep the existing answer and offer a retry
    }
    muse_review_snapshot_t snapshot;
    muse_review_snapshot(incoming, MUSE_REVIEW_CAP, &snapshot);
    if (!snapshot.available) { heap_caps_free(incoming); return; }
    prepare_display(incoming, MUSE_REVIEW_CAP, snapshot.shortened);

    int old_y = lv_obj_get_scroll_y(s_scroll);
    s_previous_label = s_label;
    s_previous_display = s_display;
    s_display = incoming;
    s_revision = snapshot.revision;
    s_epoch = snapshot.epoch;
    s_withdrawn = snapshot.withdrawn;
    /* Put the new answer before the old one. Offset the viewport by the same
     * amount, so tapping doesn't jump the text under the reader's finger.
     * Scrolling to zero then brings the new answer into view naturally. */
    s_label = lv_label_create(s_scroll);
    lv_obj_set_width(s_label, 308);
    lv_label_set_long_mode(s_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_label, s_font_for(s_display), 0);
    muse_theme_set_style_text_color(s_label, lv_color_hex(0xd8d2ff), 0);
    lv_obj_set_style_text_line_space(s_label, 6, 0);
    lv_obj_set_style_text_align(s_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_remove_flag(s_label, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text_static(s_label, s_display);
    lv_obj_update_layout(s_label);
    int shift = lv_obj_get_height(s_label) + 24;
    lv_obj_set_y(s_previous_label, shift);
    lv_obj_update_layout(s_scroll);
    lv_obj_scroll_to_y(s_scroll, old_y + shift, LV_ANIM_OFF);
    lv_obj_add_flag(s_new, LV_OBJ_FLAG_HIDDEN);
    s_transition = true;
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, s_scroll);
    lv_anim_set_exec_cb(&animation, scroll_reply);
    lv_anim_set_values(&animation, lv_obj_get_scroll_y(s_scroll), 0);
    lv_anim_set_duration(&animation, 350);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_in_out);
    lv_anim_set_completed_cb(&animation, finish_transition);
    lv_anim_start(&animation);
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
    lv_obj_set_style_text_font(title, muse_lang_label_font(lv_label_get_text(title), &lv_font_unscii_16), 0);
    muse_theme_set_style_text_color(title, lv_color_hex(0x8b84a8), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 55);

    s_scroll = lv_obj_create(s_tile);
    lv_obj_remove_style_all(s_scroll);
    lv_obj_set_size(s_scroll, 320, 280);
    lv_obj_align(s_scroll, LV_ALIGN_TOP_MID, 0, 106);
    lv_obj_set_scroll_dir(s_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_scroll, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_remove_flag(s_scroll, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_style_pad_all(s_scroll, 4, 0);
    muse_theme_set_style_bg_color(s_scroll, lv_color_hex(0x8b84a8), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_scroll, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_scroll, 2, LV_PART_SCROLLBAR);

    s_label = lv_label_create(s_scroll);
    lv_obj_set_width(s_label, 308);
    lv_label_set_long_mode(s_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_label, s_font_for(muse_lang_menu("No reply yet")), 0);
    muse_theme_set_style_text_color(s_label, lv_color_hex(0xd8d2ff), 0);
    lv_obj_set_style_text_line_space(s_label, 6, 0);
    lv_obj_set_style_text_align(s_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_text(s_label, muse_lang_menu("No reply yet"));
    lv_obj_remove_flag(s_label, LV_OBJ_FLAG_CLICKABLE);


    s_new = lv_button_create(s_tile);
    lv_obj_set_size(s_new, 190, 42);
    lv_obj_align(s_new, LV_ALIGN_TOP_MID, 0, 372);
    muse_theme_set_style_bg_color(s_new, lv_color_hex(0xa77dff), 0);
    lv_obj_set_style_radius(s_new, 21, 0);
    lv_obj_set_style_shadow_width(s_new, 0, 0);
    lv_obj_t *new_label = lv_label_create(s_new);
    lv_label_set_text(new_label, muse_lang_menu("New reply"));
    lv_obj_set_style_text_font(new_label, muse_lang_label_font(lv_label_get_text(new_label), &lv_font_unscii_16), 0);
    lv_obj_align(new_label, LV_ALIGN_CENTER, -16, 0);
    lv_obj_t *arrow = lv_label_create(s_new);
    lv_label_set_text(arrow, LV_SYMBOL_DOWN);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_20, 0);
    lv_obj_align(arrow, LV_ALIGN_CENTER, 76, 0);
    lv_obj_add_event_cb(s_new, new_reply_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(s_new, LV_OBJ_FLAG_HIDDEN);
}

lv_obj_t *muse_latest_reply_tile(void) { return s_tile; }

void muse_latest_reply_set_visible(bool visible)
{
    /* Returning is a reread: retain this answer and its scroll position.
     * A newer stored answer is offered by the button instead of replacing it. */
    if (!visible && s_transition) {
        lv_anim_delete(s_scroll, scroll_reply);
        finish_transition(NULL);
    }
    if (visible && !s_visible) {
        muse_review_snapshot_t snapshot;
        muse_review_snapshot(NULL, 0, &snapshot);
        /* The kept answer forgotten (another account, muse_review_forget()): the copy shown goes with it, whatever
         * the new account has stored since. */
        if (!s_display || !s_revision || snapshot.epoch != s_epoch || snapshot.withdrawn != s_withdrawn) load_reply();
    }
    s_visible = visible;
}

void muse_latest_reply_tick(void)
{
#if LV_USE_SNAPSHOT
    int action = atomic_exchange(&s_bench_action, 0);
    if (action && s_tile) {
        lv_tileview_set_tile(lv_obj_get_parent(s_tile), s_tile, LV_ANIM_OFF);
        if (action == 2) lv_obj_scroll_by(s_scroll, 0, -200, LV_ANIM_OFF);
        if (action == 4) {
            /* A synthetic oversized answer for repeatable hardware checks. */
            uint32_t turn = muse_review_turn();
            char part[512];
            memset(part, 'a', sizeof(part) - 1);
            for (size_t i = 31; i < sizeof(part) - 1; i += 32) part[i] = '\n';
            part[sizeof(part) - 1] = '\0';
            for (unsigned i = 0; i < 80; i++) muse_review_store(turn, part);
        }
        if (action == 3 || action == 4) new_reply_cb(NULL);
        if (action == 5) lv_obj_scroll_to_y(s_scroll, LV_COORD_MAX, LV_ANIM_OFF);
    }
#endif
    if (!s_visible || s_transition) return;
    muse_review_snapshot_t snapshot;
    muse_review_snapshot(NULL, 0, &snapshot);
    if (snapshot.epoch != s_epoch || snapshot.withdrawn != s_withdrawn) {
        load_reply();   /* forgotten while shown, or a reply in it taken back */
        return;
    }
    lv_obj_set_flag(s_new, LV_OBJ_FLAG_HIDDEN,
                    !snapshot.available || snapshot.revision == s_revision);
}

/* The inline view follows the automatic caption budget. The separate
 * Latest Reply tile keeps the full answer and its own scroll position. */
#define READER_CAP 1024
#define READER_WIDTH 340
#define READER_HEIGHT 184
#define READER_LINE_SPACE 10
#define READER_FADE_MS 420
#define READER_HOLD_MS 12000

static lv_obj_t *s_reader_box, *s_lines, *s_phrase, *s_dots_wait[3];
static char *s_preview;
static uint32_t s_key, s_fade_at, s_touched;
static size_t s_next;
static bool s_follow, s_complete, s_dismissed;

static void reader_touch(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        s_touched = lv_tick_get();
        s_follow = false;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_SCROLL_END) {
        /* Momentum can take a swipe to the bottom after the finger lifts. */
        s_follow = lv_obj_get_scroll_bottom(s_reader_box) <= 2;
    } else if (code == LV_EVENT_SHORT_CLICKED && s_complete) {
        s_dismissed = true;
    }
}

static void build_reader(lv_obj_t *face)
{
    s_reader_box = lv_obj_create(face);
    lv_obj_remove_style_all(s_reader_box);
    lv_obj_set_size(s_reader_box, READER_WIDTH, READER_HEIGHT);
    lv_obj_align(s_reader_box, LV_ALIGN_TOP_MID, 0, 166);
    lv_obj_set_scroll_dir(s_reader_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_reader_box, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(s_reader_box, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_add_event_cb(s_reader_box, reader_touch, LV_EVENT_ALL, NULL);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *dot = s_dots_wait[i] = lv_obj_create(s_reader_box);
        lv_obj_remove_style_all(dot);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_align(dot, LV_ALIGN_CENTER, (i - 1) * 21, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        muse_theme_set_style_bg_color(dot, lv_color_hex(0xd8d2ff), 0);
    }
    s_lines = lv_label_create(s_reader_box);
    s_phrase = lv_label_create(s_reader_box);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *label = i ? s_phrase : s_lines;
        lv_obj_set_width(label, READER_WIDTH);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_line_space(label, READER_LINE_SPACE, 0);
        muse_theme_set_style_text_color(label, lv_color_hex(0xeeeeff), 0);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_label_set_text_static(label, "");
    }
}

/* Two labels regardless of reply length. Fade only the new line, keeping
 * already read words still. Catch up directly after an offscreen frame. */
static void reader_advance(const lv_font_t *font, float progress)
{
    size_t len = strlen(s_preview);
    if (s_next < len && s_next <= (size_t)(progress * len)) {
        lv_text_attributes_t attr;
        lv_text_attributes_init(&attr);
        attr.max_width = READER_WIDTH;
        size_t start;
        do {
            start = s_next;
            s_next += lv_text_get_next_line(s_preview + start, len - start, font, NULL, &attr);
            if (s_next == start) return;
        } while (s_next < len && s_next <= (size_t)(progress * len));
        size_t end = s_next;
        while (end > start && (s_preview[end - 1] == '\n' || s_preview[end - 1] == ' ')) end--;
        char saved = s_preview[end];
        s_preview[end] = '\0';
        lv_label_set_text(s_phrase, s_preview + start);
        s_preview[end] = saved;
        while (start && (s_preview[start - 1] == '\n' || s_preview[start - 1] == ' ')) start--;
        saved = s_preview[start];
        s_preview[start] = '\0';
        lv_label_set_text(s_lines, s_preview);
        s_preview[start] = saved;
        lv_obj_update_layout(s_lines);
        lv_obj_set_y(s_phrase, start ? lv_obj_get_height(s_lines) + READER_LINE_SPACE : 0);
        lv_obj_update_layout(s_reader_box);
        if (s_follow) {
            int y = lv_obj_get_scroll_y(s_reader_box) + lv_obj_get_scroll_bottom(s_reader_box);
            lv_obj_scroll_to_y(s_reader_box, LV_MAX(0, y), LV_ANIM_ON);
        }
        s_fade_at = lv_tick_get();
    }
    uint32_t elapsed = lv_tick_elaps(s_fade_at);
    lv_opa_t opacity = elapsed >= READER_FADE_MS ? LV_OPA_COVER : elapsed * LV_OPA_COVER / READER_FADE_MS;
    if (lv_obj_get_style_text_opa(s_phrase, 0) != opacity) lv_obj_set_style_text_opa(s_phrase, opacity, 0);
}

bool muse_reader_tick(lv_obj_t *face, const lv_font_t *font, muse_mode_t mode, bool allowed)
{
    muse_reader_t reader = muse_state_reader();
    bool waiting = allowed && mode == MUSE_MODE_THINKING && reader.waiting;
    uint32_t key = allowed && mode == MUSE_MODE_SPEAKING ? reader.key : 0;
    if (allowed && mode == MUSE_MODE_IDLE && s_complete && !s_dismissed &&
        lv_tick_elaps(s_touched) < READER_HOLD_MS) {
        /* An error, hint or other idle caption takes precedence. */
        char status[2] = "";
        uint32_t version = UINT32_MAX;
        muse_state_caption(status, sizeof(status), &version);
        if (!status[0]) key = s_key;
        reader.progress = 1;
    }
    if (key && !s_preview) s_preview = heap_caps_malloc(READER_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool shortened = false;
    if (key && (!s_preview || !muse_review_copy(key, key == s_key ? NULL : s_preview, READER_CAP, &shortened))) key = 0;
    if (!key && !waiting) {
        if (s_reader_box && !lv_obj_has_flag(s_reader_box, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(s_reader_box, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text_static(s_lines, "");
            lv_label_set_text_static(s_phrase, "");
            if (s_preview) memset(s_preview, 0, READER_CAP);
        }
        s_key = 0;
        s_complete = false;
        return false;
    }
    if (!s_reader_box) build_reader(face);
    lv_obj_remove_flag(s_reader_box, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < 3; i++) {
        lv_obj_set_flag(s_dots_wait[i], LV_OBJ_FLAG_HIDDEN, !waiting);
        if (waiting) {
            int phase = (lv_tick_get() + (3 - i) * 150) % 1050;
            lv_obj_set_style_bg_opa(s_dots_wait[i], 60 + LV_ABS(phase - 525) / 3, 0);
        }
    }
    if (key != s_key || lv_obj_get_style_text_font(s_lines, 0) != font) {
        if (key && key != s_key) {
            prepare_display(s_preview, READER_CAP, shortened);
        }
        s_key = key;
        s_next = 0;
        s_follow = true;
        s_dismissed = false;
        /* Keep the first line whole when following the last one. */
        int pitch = lv_font_get_line_height(font) + READER_LINE_SPACE;
        lv_obj_set_height(s_reader_box, ((READER_HEIGHT + READER_LINE_SPACE) / pitch) * pitch - READER_LINE_SPACE);
        lv_obj_set_style_text_font(s_lines, font, 0);
        lv_obj_set_style_text_font(s_phrase, font, 0);
        lv_label_set_text_static(s_lines, "");
        lv_label_set_text_static(s_phrase, "");
        lv_obj_scroll_to_y(s_reader_box, 0, LV_ANIM_OFF);
    }
    if (mode == MUSE_MODE_SPEAKING) s_touched = lv_tick_get();
    s_complete = key && reader.progress >= .99f;
    if (key) reader_advance(font, reader.progress);
    return true;
}
