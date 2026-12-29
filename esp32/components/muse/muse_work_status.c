/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0.
 */
#include "muse_work_status.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "muse_lang.h"
#include "muse_theme_lvgl.h"
#include "sdkconfig.h"
#if CONFIG_MUSE_VOICE_SESSION
#include "muse_chat.h"
#endif
#include "src/widgets/label/lv_label_private.h"

#define WORK_MAX 4
#define WORK_TITLE 64
#define WORK_JSON_MAX 1024
#define WORK_CLOCK_SET_AFTER 1704067200LL
#define WORK_MAX_EPOCH 253402300799LL
#define WORK_PULL_DEBOUNCE_US (60LL * 1000000)
#define WORK_PULL_MESSAGE \
    "[Wave Charm status pull] Status screen opened. Refresh the work grid now via pam.work_status, then reply with one short line."
#define WORK_QUAD_W 140
#define WORK_DOT_PX 12
#define WORK_AGE_OFFSET_X 20
#define WORK_AGE_W_FULL (WORK_QUAD_W - WORK_AGE_OFFSET_X)
#define WORK_STALE_W 44
#define WORK_AGE_W_STALE (WORK_QUAD_W - WORK_AGE_OFFSET_X - WORK_STALE_W - 4)
#define WORK_TITLE_OFFSET_Y 29
#define WORK_TITLE_H 88

typedef enum { WORK_PROGRESS, WORK_WAITING, WORK_DONE, WORK_BLOCKED } work_state_t;
typedef struct {
    char title[WORK_TITLE];
    work_state_t state;
    int64_t updated_at;
    bool has_updated_at;
} work_item_t;
typedef struct {
    work_item_t item[WORK_MAX];
    unsigned count;
    bool received;
    int64_t received_us;
} work_snapshot_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_epoch = 1;
static work_snapshot_t s_snapshot;
static bool s_pull_sent;
static int64_t s_last_pull_us;
static lv_obj_t *s_title[WORK_MAX], *s_dot[WORK_MAX], *s_stale[WORK_MAX], *s_age[WORK_MAX];
static bool s_stale_visible[WORK_MAX];
static uint32_t s_dot_color[WORK_MAX];

uint32_t muse_work_status_epoch(void)
{
    portENTER_CRITICAL(&s_lock);
    uint32_t epoch = s_epoch;
    portEXIT_CRITICAL(&s_lock);
    return epoch;
}

void muse_work_status_forget(void)
{
    portENTER_CRITICAL(&s_lock);
    s_epoch++;
    memset(&s_snapshot, 0, sizeof(s_snapshot));
    s_pull_sent = false;
    s_last_pull_us = 0;
    portEXIT_CRITICAL(&s_lock);
}

static bool work_state(const char *text, work_state_t *out)
{
    static const char *const names[] = { "in_progress", "waiting_for_utsav", "done", "blocked" };
    for (unsigned i = 0; i < WORK_MAX; i++) {
        if (!strcmp(text, names[i])) {
            *out = (work_state_t)i;
            return true;
        }
    }
    return false;
}

bool muse_work_status_receive(const char *json, uint32_t epoch)
{
    if (!json || strnlen(json, WORK_JSON_MAX + 1) > WORK_JSON_MAX) return false;
    const char *end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(json, strlen(json) + 1, &end, false);
    while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) end++;
    if (!cJSON_IsArray(root) || !end || *end) {
        cJSON_Delete(root);
        return false;
    }
    work_snapshot_t next = {0};
    bool valid = true;
    for (cJSON *item = root->child; item; item = item->next) {
        cJSON *title = cJSON_GetObjectItem(item, "title");
        cJSON *state = cJSON_GetObjectItem(item, "status");
        cJSON *updated = cJSON_GetObjectItem(item, "updated_at");
        if (next.count == WORK_MAX || !cJSON_IsObject(item) || !cJSON_IsString(title) ||
            !title->valuestring || !title->valuestring[0] || strlen(title->valuestring) >= WORK_TITLE ||
            !cJSON_IsString(state) || !state->valuestring ||
            !work_state(state->valuestring, &next.item[next.count].state)) {
            valid = false;
            break;
        }
        if (updated) {
            double value = updated->valuedouble;
            if (!cJSON_IsNumber(updated) || !(value >= 0 && value <= WORK_MAX_EPOCH) ||
                value != (double)(int64_t)value) {
                valid = false;
                break;
            }
            next.item[next.count].updated_at = (int64_t)value;
            next.item[next.count].has_updated_at = true;
        }
        for (const unsigned char *p = (const unsigned char *)title->valuestring; *p; p++) {
            if (*p < 0x20 || *p == 0x7f) valid = false;
        }
        if (!valid) break;
        memcpy(next.item[next.count].title, title->valuestring, strlen(title->valuestring) + 1);
        next.count++;
    }
    cJSON_Delete(root);
    if (!valid) return false;
    next.received = true;
    next.received_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    bool current = epoch == s_epoch;
    if (current) s_snapshot = next;
    portEXIT_CRITICAL(&s_lock);
    return current;
}

static bool work_stale(bool received, int64_t then, int64_t now)
{
    return received && now >= then && now - then >= 720000000;
}

static bool work_pull_recent(bool have, int64_t then, int64_t now)
{
    return have && now >= then && now - then < WORK_PULL_DEBOUNCE_US;
}

bool muse_work_status_request_refresh(bool locked, bool in_call, bool recording)
{
    if (locked || in_call || recording) return false;
#if CONFIG_MUSE_VOICE_SESSION
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    bool skip = work_pull_recent(s_pull_sent, s_last_pull_us, now) ||
                work_pull_recent(s_snapshot.received, s_snapshot.received_us, now);
    portEXIT_CRITICAL(&s_lock);
    if (skip) return false;
    if (!muse_chat_silent_status_turn(WORK_PULL_MESSAGE)) return false;
    portENTER_CRITICAL(&s_lock);
    s_pull_sent = true;
    s_last_pull_us = now;
    portEXIT_CRITICAL(&s_lock);
    return true;
#else
    return false;
#endif
}

static bool work_is_hex(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* LVGL's recolor parser swallows any '#' through the next space, so enable
 * recolor only when every '#' belongs to a complete #RRGGBB ...# span. */
static bool work_has_recolor(const char *s)
{
    bool found = false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p != '#') continue;
        for (int i = 1; i <= 6; i++) {
            if (!work_is_hex(p[i])) return false;
        }
        if (p[7] != ' ') return false;
        const unsigned char *text = p + 8;
        if (!*text || *text == '#') return false;
        const unsigned char *end = text;
        while (*end && *end != '#') end++;
        if (*end != '#') return false;
        found = true;
        p = end;
    }
    return found;
}

static void work_age(char *out, size_t cap, bool has_time, int64_t updated_at, int64_t now)
{
    out[0] = '\0';
    if (!has_time || now < WORK_CLOCK_SET_AFTER) return;
    int64_t age = updated_at > now ? 0 : now - updated_at;
    if (age < 60) snprintf(out, cap, "just now");
    else if (age < 3600) snprintf(out, cap, "%lldm ago", (long long)(age / 60));
    else if (age < 86400) snprintf(out, cap, "%lldh ago", (long long)(age / 3600));
    else if (age < 86400000) snprintf(out, cap, "%lldd ago", (long long)(age / 86400));
    else snprintf(out, cap, "999d+ ago");
}

static lv_obj_t *label(lv_obj_t *parent, int x, int y, int width, const lv_font_t *font)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_width(obj, width);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

lv_obj_t *muse_work_status_build(lv_obj_t *tileview)
{
    lv_obj_t *tile = lv_tileview_add_tile(tileview, 1, 0, LV_DIR_HOR);
    lv_obj_set_style_bg_color(tile, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_set_style_border_width(tile, 0, 0);
    lv_obj_set_scrollbar_mode(tile, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *grid = lv_obj_create(tile);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, 466, 466);
    lv_obj_center(grid);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    for (unsigned i = 0; i < 2; i++) {
        lv_obj_t *line = lv_obj_create(grid);
        lv_obj_remove_style_all(line);
        lv_obj_set_pos(line, i ? 0 : 232, i ? 232 : 0);
        lv_obj_set_size(line, i ? 466 : 2, i ? 2 : 466);
        lv_obj_set_style_bg_color(line, lv_color_hex(0x45404f), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    for (unsigned i = 0; i < WORK_MAX; i++) {
        int x = i % 2 ? 251 : 75;
        int y = i / 2 ? 281 : 75;
        s_title[i] = label(grid, x, y + WORK_TITLE_OFFSET_Y, WORK_QUAD_W, &lv_font_montserrat_20);
        lv_obj_set_height(s_title[i], WORK_TITLE_H);
        lv_label_set_long_mode(s_title[i], LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        /* LVGL's scrolling mode otherwise disables wrapping. */
        ((lv_label_t *)s_title[i])->expand = 0;
        lv_obj_set_style_text_align(s_title[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_color(s_title[i], lv_color_white(), 0);
        s_stale[i] = label(grid, x + WORK_QUAD_W - WORK_STALE_W, y, WORK_STALE_W, &lv_font_montserrat_16);
        lv_label_set_text(s_stale[i], muse_lang_menu("Stale"));
        lv_obj_set_style_text_align(s_stale[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_color(s_stale[i], lv_color_hex(0xb9b2ca), 0);
        lv_obj_add_flag(s_stale[i], LV_OBJ_FLAG_HIDDEN);
        s_stale_visible[i] = false;
        s_dot[i] = lv_obj_create(grid);
        lv_obj_remove_style_all(s_dot[i]);
        lv_obj_set_pos(s_dot[i], x, y + 3);
        lv_obj_set_size(s_dot[i], WORK_DOT_PX, WORK_DOT_PX);
        lv_obj_set_style_radius(s_dot[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(s_dot[i], LV_OPA_COVER, 0);
        lv_obj_remove_flag(s_dot[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        s_dot_color[i] = UINT32_MAX;
        s_age[i] = label(grid, x + WORK_AGE_OFFSET_X, y, WORK_AGE_W_FULL, &lv_font_montserrat_16);
        lv_obj_set_height(s_age[i], lv_font_get_line_height(&lv_font_montserrat_16));
        lv_label_set_long_mode(s_age[i], LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        lv_obj_set_style_text_align(s_age[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_color(s_age[i], lv_color_hex(0xb9b2ca), 0);
        lv_label_set_text(s_age[i], "");
    }
    muse_work_status_tick();
    return tile;
}

void muse_work_status_tick(void)
{
    if (!s_title[0]) return;
    work_snapshot_t snapshot;
    portENTER_CRITICAL(&s_lock);
    snapshot = s_snapshot;
    portEXIT_CRITICAL(&s_lock);
    static const uint32_t colors[] = { 0x8bc4ff, 0xffd184, 0xa2e2ad, 0xffa4a4 };
    bool stale = work_stale(snapshot.received, snapshot.received_us, esp_timer_get_time());
    int64_t wall_now = (int64_t)time(NULL);
    for (unsigned i = 0; i < WORK_MAX; i++) {
        bool have = snapshot.received && i < snapshot.count;
        const char *title = have ? snapshot.item[i].title :
            muse_lang_menu(!snapshot.received && i == 0 ? "Awaiting Pam" : "No item");
        const lv_font_t *font = muse_lang_label_font(title, &lv_font_montserrat_20);
        bool changed = strcmp(lv_label_get_text(s_title[i]), title) != 0;
        if (changed) {
            lv_label_set_recolor(s_title[i], work_has_recolor(title));
            lv_obj_set_style_text_font(s_title[i], font, 0);
            lv_label_set_text(s_title[i], title);
        }
        uint32_t color = have ? colors[snapshot.item[i].state] : 0xb9b2ca;
        if (s_dot_color[i] != color) {
            lv_obj_set_style_bg_color(s_dot[i], lv_color_hex(color), 0);
            s_dot_color[i] = color;
        }
        bool show_stale = stale && (have || (!snapshot.count && i == 0));
        if (s_stale_visible[i] != show_stale || changed) {
            lv_obj_set_flag(s_stale[i], LV_OBJ_FLAG_HIDDEN, !show_stale);
            lv_obj_set_width(s_age[i], show_stale ? WORK_AGE_W_STALE : WORK_AGE_W_FULL);
            int line = lv_font_get_line_height(font);
            lv_obj_set_height(s_title[i], line > 0 && line <= WORK_TITLE_H ? WORK_TITLE_H - WORK_TITLE_H % line : WORK_TITLE_H);
            s_stale_visible[i] = show_stale;
        }
        char age[24];
        work_age(age, sizeof(age), have && snapshot.item[i].has_updated_at,
                 snapshot.item[i].updated_at, wall_now);
        if (strcmp(lv_label_get_text(s_age[i]), age)) lv_label_set_text(s_age[i], age);
    }
}
