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

/*
 * The shared launcher (muse_app_launcher.h): the installed apps of every
 * engine in this firmware as one list on the app view. Its own task owns
 * the LVGL objects; LVGL callbacks and the view's input only post to it.
 * The list is re-read about once a second while it's open, so an install
 * or removal that finishes later (an engine's store task) shows up.
 *
 * Touch: scroll, tap a row to open it, hold one to remove it (after
 * asking). Buttons: the second button (or Down) moves, the talk button
 * (or Enter) opens on release, Back closes. The power key, or the exit
 * button held 2 s (muse_app_view.c), closes it as it closes an app.
 */

#include "muse_app_launcher.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "muse_app_view.h"
#include "muse_state.h"
#include "muse_voice.h"
#if CONFIG_MUSE_VIDEO
#include "muse_video.h"
#endif

static const char *TAG = "app_launcher";

#define MAX_PROVIDERS 4
#define ROW_H 64

enum { MSG_SHOW, MSG_INPUT, MSG_TAP, MSG_HOLD, MSG_ANSWER, MSG_EXIT };

typedef struct {
    int kind;
    int a, b;
} msg_t;

typedef struct {
    const muse_app_launcher_provider_t *provider;
    muse_app_launcher_entry_t entry;
} row_t;

static const muse_app_launcher_provider_t *s_providers[MAX_PROVIDERS];
static int s_n_providers;
static QueueHandle_t s_queue;
static atomic_bool s_open;

/* The launcher task's own. */
static row_t s_rows[MUSE_APP_LAUNCHER_MAX];
static int s_count;      /* apps listed; the Close row is row s_count */
static int s_sel;
static bool s_asking;    /* the remove confirmation is up */
static int s_ask_row;
static uint32_t s_view_gen;
static int64_t s_hold_us; /* a hold just asked: the release's tap is not one */
static lv_obj_t *s_list, *s_ask;

static void post(int kind, int a, int b)
{
    msg_t m = {.kind = kind, .a = a, .b = b};
    if (s_queue) {
        xQueueSend(s_queue, &m, 0);
    }
}

static void view_input(int type, int a, int b)
{
    post(MSG_INPUT, type, (a << 8) | (b & 0xFF));
}

static void view_exit(int reason)
{
    post(MSG_EXIT, reason, 0);
}

/* ---- Building the list (launcher task, LVGL's lock held) ---- */

static void on_row(lv_event_t *e)
{
    int row = (int)(intptr_t)lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED) {
        post(MSG_HOLD, row, 0);
    } else if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        post(MSG_TAP, row, 0);
    }
}

static void on_answer(lv_event_t *e)
{
    post(MSG_ANSWER, (int)(intptr_t)lv_event_get_user_data(e), 0);
}

static int collect(row_t *rows)
{
    int n = 0;
    static muse_app_launcher_entry_t entries[MUSE_APP_LAUNCHER_MAX];
    for (int p = 0; p < s_n_providers && n < MUSE_APP_LAUNCHER_MAX; p++) {
        int got = s_providers[p]->list(entries, MUSE_APP_LAUNCHER_MAX - n);
        for (int i = 0; i < got && n < MUSE_APP_LAUNCHER_MAX; i++) {
            rows[n].provider = s_providers[p];
            rows[n].entry = entries[i];
            n++;
        }
    }
    return n;
}

static bool same_rows(const row_t *a, int na, const row_t *b, int nb)
{
    if (na != nb) {
        return false;
    }
    for (int i = 0; i < na; i++) {
        if (a[i].provider != b[i].provider || strcmp(a[i].entry.id, b[i].entry.id) ||
            strcmp(a[i].entry.name, b[i].entry.name)) {
            return false;
        }
    }
    return true;
}

static void build(void)
{
    lv_obj_t *root = muse_app_view_root();
    if (!root) {
        return;
    }
    lv_obj_clean(root);
    s_ask = NULL;
    int w, h;
    bool round;
    muse_app_view_size(&w, &h, &round);
    int pad = round ? w / 7 : 16;

    lv_obj_t *title = lv_label_create(root);
    lv_label_set_text(title, "Apps");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, pad / 2);

    s_list = lv_obj_create(root);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_pos(s_list, pad, pad / 2 + 44);
    lv_obj_set_size(s_list, w - 2 * pad, h - pad - 60);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_list, 8, 0);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);

    if (s_count == 0) {
        lv_obj_t *none = lv_label_create(s_list);
        lv_label_set_text(none, "No apps installed");
        lv_obj_set_style_text_color(none, lv_color_hex(0x8E8E93), 0);
    }
    for (int i = 0; i <= s_count; i++) {
        lv_obj_t *row = lv_button_create(s_list);
        lv_obj_set_size(row, lv_pct(100), ROW_H);
        lv_obj_set_style_radius(row, 16, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(i == s_sel ? 0x3A3A3C : 0x1C1C1E), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_add_event_cb(row, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        if (i < s_count) {
            lv_obj_add_event_cb(row, on_row, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);
        }
        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, i < s_count ? s_rows[i].entry.name : "Close");
        lv_obj_set_style_text_font(name, &lv_font_montserrat_20, 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 16, 0);
        if (i < s_count) {
            lv_obj_t *kind = lv_label_create(row);
            lv_label_set_text(kind, s_rows[i].provider->kind);
            lv_obj_set_style_text_color(kind, lv_color_hex(0x8E8E93), 0);
            lv_obj_align(kind, LV_ALIGN_RIGHT_MID, -16, 0);
        }
        if (i == s_sel) {
            lv_obj_scroll_to_view(row, LV_ANIM_OFF);
        }
    }

    if (s_asking && s_ask_row < s_count) {
        s_ask = lv_obj_create(root);
        lv_obj_set_size(s_ask, w - 2 * pad, 180);
        lv_obj_center(s_ask);
        lv_obj_set_style_radius(s_ask, 20, 0);
        lv_obj_set_style_bg_color(s_ask, lv_color_hex(0x2C2C2E), 0);
        lv_obj_set_style_bg_opa(s_ask, LV_OPA_COVER, 0);
        lv_obj_remove_flag(s_ask, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *q = lv_label_create(s_ask);
        char text[MUSE_APP_LAUNCHER_NAME_MAX + 16];
        snprintf(text, sizeof text, "Remove %s?", s_rows[s_ask_row].entry.name);
        lv_label_set_text(q, text);
        lv_obj_set_style_text_font(q, &lv_font_montserrat_20, 0);
        lv_obj_align(q, LV_ALIGN_TOP_MID, 0, 24);
        lv_obj_t *remove = lv_button_create(s_ask);
        lv_obj_set_size(remove, 130, 56);
        lv_obj_align(remove, LV_ALIGN_BOTTOM_LEFT, 20, -20);
        lv_obj_set_style_bg_color(remove, lv_color_hex(0xE5484D), 0);
        lv_obj_t *rl = lv_label_create(remove);
        lv_label_set_text(rl, "Remove");
        lv_obj_center(rl);
        lv_obj_add_event_cb(remove, on_answer, LV_EVENT_CLICKED, (void *)(intptr_t)1);
        lv_obj_t *keep = lv_button_create(s_ask);
        lv_obj_set_size(keep, 130, 56);
        lv_obj_align(keep, LV_ALIGN_BOTTOM_RIGHT, -20, -20);
        lv_obj_t *kl = lv_label_create(keep);
        lv_label_set_text(kl, "Keep");
        lv_obj_center(kl);
        lv_obj_add_event_cb(keep, on_answer, LV_EVENT_CLICKED, (void *)(intptr_t)0);
    }
}

static void refresh(bool force)
{
    static row_t rows[MUSE_APP_LAUNCHER_MAX];
    int n = collect(rows);
    if (!force && same_rows(rows, n, s_rows, s_count)) {
        return;
    }
    memcpy(s_rows, rows, sizeof(row_t) * n);
    s_count = n;
    if (s_sel > s_count) {
        s_sel = s_count;
    }
    if (s_asking && s_ask_row >= s_count) {
        s_asking = false;
    }
    muse_app_view_lock();
    build();
    muse_app_view_unlock();
}

static void close_launcher(void)
{
    if (!atomic_load(&s_open)) {
        return;
    }
    atomic_store(&s_open, false);
    s_asking = false;
    muse_app_view_close_gen(s_view_gen);
}

static void show_launcher(void)
{
    if (muse_voice_in_call()) {
        return;
    }
#if CONFIG_MUSE_VIDEO
    if (muse_video_is_open()) {
        return;
    }
#endif
    static const muse_app_view_cbs_t cbs = {.input = view_input, .exit = view_exit};
    if (!muse_app_view_open(&cbs)) {
        return;
    }
    s_view_gen = muse_app_view_generation();
    atomic_store(&s_open, true);
    s_asking = false;
    s_sel = 0;
    muse_state_set_asleep(false);
    muse_state_poke();
    refresh(true);
    ESP_LOGI(TAG, "launcher open: %d apps", s_count);
}

static void open_row(int row)
{
    if (row >= s_count) { /* the Close row */
        close_launcher();
        return;
    }
    const muse_app_launcher_provider_t *provider = s_rows[row].provider;
    char id[MUSE_APP_LAUNCHER_ID_MAX];
    snprintf(id, sizeof id, "%s", s_rows[row].entry.id);
    atomic_store(&s_open, false);
    s_asking = false;
    muse_app_view_close_gen(s_view_gen);
    if (!provider->launch(id)) {
        ESP_LOGW(TAG, "%s app %s wouldn't open", provider->kind, id);
        show_launcher();
    }
}

static void handle_input(int type, int packed)
{
    int a = packed >> 8, b = packed & 0xFF;
    if (type != MUSE_APP_EV_BUTTON) {
        return;
    }
    if (s_asking) {
        if (a == MUSE_APP_BUTTON_BACK && b == MUSE_APP_BTN_DOWN) {
            s_asking = false;
            refresh(true);
        }
        return;
    }
    if ((a == MUSE_APP_BUTTON_SECONDARY || a == MUSE_APP_BUTTON_DOWN) && b == MUSE_APP_BTN_DOWN) {
        s_sel = (s_sel + 1) % (s_count + 1);
        refresh(true);
    } else if (a == MUSE_APP_BUTTON_UP && b == MUSE_APP_BTN_DOWN) {
        s_sel = (s_sel + s_count) % (s_count + 1);
        refresh(true);
    } else if ((a == MUSE_APP_BUTTON_PRIMARY || a == MUSE_APP_BUTTON_ENTER) && b == MUSE_APP_BTN_UP) {
        open_row(s_sel);
    } else if (a == MUSE_APP_BUTTON_BACK && b == MUSE_APP_BTN_DOWN) {
        close_launcher();
    }
}

static void launcher_task(void *arg)
{
    (void)arg;
    for (;;) {
        msg_t m;
        if (xQueueReceive(s_queue, &m, pdMS_TO_TICKS(1000)) == pdTRUE) {
            switch (m.kind) {
            case MSG_SHOW:
                /* Also when an app took the view over us (lua.open, app.run
                 * by id): our opening is gone, so show afresh. */
                if (!atomic_load(&s_open) || muse_app_view_generation() != s_view_gen) {
                    atomic_store(&s_open, false);
                    show_launcher();
                }
                break;
            case MSG_INPUT:
                if (atomic_load(&s_open)) {
                    handle_input(m.a, m.b);
                }
                break;
            case MSG_TAP:
                if (!atomic_load(&s_open) || s_asking) {
                    break;
                }
                if (esp_timer_get_time() - s_hold_us < 700 * 1000) {
                    break; /* the release after a hold */
                }
                s_sel = m.a;
                open_row(m.a);
                break;
            case MSG_HOLD:
                if (atomic_load(&s_open) && m.a < s_count) {
                    s_hold_us = esp_timer_get_time();
                    s_asking = true;
                    s_ask_row = m.a;
                    s_sel = m.a;
                    refresh(true);
                }
                break;
            case MSG_ANSWER:
                if (atomic_load(&s_open) && s_asking) {
                    if (m.a && s_ask_row < s_count) {
                        s_rows[s_ask_row].provider->remove(s_rows[s_ask_row].entry.id);
                    }
                    s_asking = false;
                    refresh(true);
                }
                break;
            case MSG_EXIT:
                close_launcher();
                break;
            }
        } else if (atomic_load(&s_open) && !s_asking) {
            refresh(false); /* installs/removals finishing elsewhere */
        }
    }
}

void muse_app_launcher_register(const muse_app_launcher_provider_t *provider)
{
    if (!provider || s_n_providers >= MAX_PROVIDERS) {
        return;
    }
    for (int i = 0; i < s_n_providers; i++) {
        if (s_providers[i] == provider) {
            return;
        }
    }
    s_providers[s_n_providers++] = provider;
    if (!s_queue) {
        s_queue = xQueueCreateWithCaps(16, sizeof(msg_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        xTaskCreateWithCaps(launcher_task, "app_launcher", 16384, NULL, 5, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        muse_app_view_set_home(muse_app_launcher_show);
    }
    ESP_LOGI(TAG, "%s apps in the launcher", provider->kind);
}

void muse_app_launcher_show(void)
{
    post(MSG_SHOW, 0, 0);
}

bool muse_app_launcher_is_open(void)
{
    return atomic_load(&s_open);
}
