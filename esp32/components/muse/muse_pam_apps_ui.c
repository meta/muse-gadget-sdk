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

#include "muse_pam_apps_ui.h"

#if CONFIG_MUSE_PAM_BUILTIN_APPS

#include "muse_pam_apps_core.h"
#include "muse_clock.h"
#include "muse_wifi.h"

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "pam.apps";

#define PAM_FX_TIMEOUT_MS   10000
#define PAM_FX_STACK_BYTES  8192

/* NVS keys in namespace MUSE_CURR_NVS_NS ("pam_apps") */
#define NVS_KEY_INR_E6 "inr_e6"
#define NVS_KEY_USD_E6 "usd_e6"
#define NVS_KEY_DATE   "date"
#define NVS_KEY_EPOCH  "epoch"

/* ---------- Persistent RAM state (survives leaving/re-entering page) ---------- */

static muse_calc_t s_calc;
static bool s_calc_ready;

static muse_curr_t s_curr;
static bool s_curr_ready;

/* Rate cache + async fetch coordination (no LVGL access from fetch task) */
static portMUX_TYPE s_rate_lock = portMUX_INITIALIZER_UNLOCKED;
static muse_curr_rates_t s_rates;
static bool s_nvs_loaded;
static bool s_fetching;
static uint32_t s_rate_gen;
static char s_fetch_err[40];

/* Active LVGL widget pointers (valid only while page is open, cleared on drop) */
static lv_event_cb_t s_settings_back_cb;
static lv_obj_t *s_calc_expr_lbl;
static lv_obj_t *s_calc_disp_lbl;

static lv_obj_t *s_curr_amt_lbl;
static lv_obj_t *s_curr_res_lbl;
static lv_obj_t *s_curr_from_roller;
static lv_obj_t *s_curr_to_roller;
static lv_obj_t *s_curr_rate_lbl;
static lv_obj_t *s_curr_date_lbl;
static uint32_t s_curr_shown_gen;
static bool s_curr_shown_fetching;
static bool s_curr_shown_wifi;
static int64_t s_curr_shown_min;

/* ---------- Helpers ---------- */

static int64_t now_unix_s(void)
{
    int64_t ms = INT64_MIN;
    muse_clock_get(&ms, NULL, NULL);
    if (ms == INT64_MIN || ms <= 0) {
        return 0;
    }
    return ms / 1000;
}

static const lv_font_t *fit_result_font(const char *text, int max_w, bool large_default)
{
    static const lv_font_t *const SIZES[] = {
        &lv_font_montserrat_28,
        &lv_font_montserrat_20,
        &lv_font_montserrat_18,
        &lv_font_montserrat_16,
    };
    size_t start = large_default ? 0 : 1;
    for (size_t i = start; i < sizeof(SIZES) / sizeof(SIZES[0]); i++) {
        lv_point_t sz;
        lv_text_get_size(&sz, text, SIZES[i], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (sz.x <= max_w) {
            return SIZES[i];
        }
    }
    return &lv_font_montserrat_14;
}

/* Ignore swipe-right back when the active touch started on an lv_roller so
 * vertical currency scrolling never fights page back navigation. */
static void on_app_gesture(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_obj_t *active = lv_indev_get_active_obj();
    bool is_roller = (active != NULL) && lv_obj_check_type(active, &lv_roller_class);
    bool is_right = (lv_indev_get_gesture_dir(indev) == LV_DIR_RIGHT);
    if (muse_pam_apps_gesture_back_allowed(is_roller, is_right) && s_settings_back_cb) {
        lv_indev_wait_release(indev);
        s_settings_back_cb(NULL);
    }
}

static lv_obj_t *make_base_page(lv_obj_t *tile, const char *title,
                                int tx, int ty, int tw, int th,
                                lv_event_cb_t on_back, lv_event_cb_t on_gesture)
{
    (void)on_gesture;
    s_settings_back_cb = on_back;

    lv_obj_t *p = lv_obj_create(tile);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, MUSE_PAM_APP_SCREEN_W, MUSE_PAM_APP_SCREEN_H);
    lv_obj_set_style_bg_color(p, lv_color_hex(MUSE_PAM_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    /* Match muse_settings_ui.c catch_swipes() so swipe-right goes back cleanly. */
    lv_obj_remove_flag(p, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(p, on_app_gesture, LV_EVENT_GESTURE, NULL);

    lv_obj_t *hit = lv_obj_create(p);
    lv_obj_remove_style_all(hit);
    lv_obj_set_pos(hit, tx, ty);
    lv_obj_set_size(hit, tw, th);
    lv_obj_remove_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(hit, 8);
    if (on_back) {
        lv_obj_add_event_cb(hit, on_back, LV_EVENT_CLICKED, NULL);
    }

    char buf[32];
    snprintf(buf, sizeof(buf), LV_SYMBOL_LEFT " %s", title);
    lv_obj_t *lbl = lv_label_create(hit);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(MUSE_PAM_COLOR_ACCENT), 0);
    lv_label_set_text(lbl, buf);
    lv_obj_center(lbl);

    lv_obj_set_user_data(p, hit); /* matches Settings back button lookup */
    return p;
}

/* ---------- Shared keypad built on LVGL's lv_buttonmatrix (1 widget) ---------- */

typedef struct {
    uint32_t bg_hex;
    uint32_t fg_hex;
    const lv_font_t *font;
} pam_btn_style_t;

typedef struct {
    int count;
    const pam_btn_style_t *styles;
} pam_bm_ctx_t;

static void on_bm_draw_task(lv_event_t *e)
{
    lv_draw_task_t *task = lv_event_get_draw_task(e);
    if (!task) {
        return;
    }
    const lv_draw_dsc_base_t *base = (const lv_draw_dsc_base_t *)lv_draw_task_get_draw_dsc(task);
    if (!base || base->part != LV_PART_ITEMS) {
        return;
    }
    const pam_bm_ctx_t *ctx = (const pam_bm_ctx_t *)lv_event_get_user_data(e);
    if (!ctx || base->id1 >= (uint32_t)ctx->count) {
        return;
    }
    const pam_btn_style_t *st = &ctx->styles[base->id1];
    lv_obj_t *bm = lv_event_get_target(e);
    bool pressed = bm && lv_obj_has_state(bm, LV_STATE_PRESSED) &&
                   lv_buttonmatrix_get_selected_button(bm) == base->id1;
    lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(task);
    if (fill) {
        fill->color = lv_color_hex(pressed ? MUSE_PAM_COLOR_KEY_PRESSED : st->bg_hex);
        fill->opa = LV_OPA_COVER;
        fill->radius = MUSE_PAM_KEY_RADIUS;
    }
    lv_draw_label_dsc_t *lbl = lv_draw_task_get_label_dsc(task);
    if (lbl) {
        lbl->color = lv_color_hex(st->fg_hex);
        if (st->font) {
            lbl->font = st->font;
        }
    }
}

static lv_obj_t *build_shared_buttonmatrix(lv_obj_t *parent, int y, int h,
                                           const char *const *map,
                                           const pam_bm_ctx_t *style_ctx,
                                           lv_event_cb_t on_value_changed)
{
    lv_obj_t *bm = lv_buttonmatrix_create(parent);
    lv_obj_remove_style_all(bm);
    lv_obj_set_pos(bm, MUSE_PAM_KEYPAD_X, y);
    lv_obj_set_size(bm, MUSE_PAM_KEYPAD_W, h);
    lv_obj_set_style_bg_opa(bm, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(bm, 0, 0);
    lv_obj_set_style_pad_row(bm, MUSE_PAM_KEY_GAP, 0);
    lv_obj_set_style_pad_column(bm, MUSE_PAM_KEY_GAP, 0);

    lv_obj_set_style_bg_color(bm, lv_color_hex(MUSE_PAM_COLOR_KEY_NUM), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(bm, lv_color_hex(MUSE_PAM_COLOR_KEY_PRESSED), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(bm, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_radius(bm, MUSE_PAM_KEY_RADIUS, LV_PART_ITEMS);
    lv_obj_set_style_text_font(bm, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_obj_set_style_text_color(bm, lv_color_hex(MUSE_PAM_COLOR_TEXT), LV_PART_ITEMS);

    lv_buttonmatrix_set_map(bm, map);
    lv_buttonmatrix_set_button_ctrl_all(bm, LV_BUTTONMATRIX_CTRL_NO_REPEAT);

    lv_obj_add_flag(bm, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(bm, on_bm_draw_task, LV_EVENT_DRAW_TASK_ADDED, (void *)style_ctx);
    lv_obj_add_event_cb(bm, on_value_changed, LV_EVENT_VALUE_CHANGED, NULL);
    return bm;
}

/* ---------- NVS cache & HTTPS fetch-on-every-open (mirrors main/pam_ota.c) ---------- */

static void nvs_load_once(void)
{
    portENTER_CRITICAL(&s_rate_lock);
    bool already = s_nvs_loaded;
    portEXIT_CRITICAL(&s_rate_lock);
    if (already) {
        return;
    }

    muse_curr_rates_t loaded;
    memset(&loaded, 0, sizeof(loaded));

    nvs_handle_t h;
    if (nvs_open(MUSE_CURR_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        int64_t inr = 0, usd = 0, epoch = 0;
        size_t dlen = sizeof(loaded.date);
        esp_err_t r1 = nvs_get_i64(h, NVS_KEY_INR_E6, &inr);
        esp_err_t r2 = nvs_get_i64(h, NVS_KEY_USD_E6, &usd);
        esp_err_t r3 = nvs_get_str(h, NVS_KEY_DATE, loaded.date, &dlen);
        esp_err_t r4 = nvs_get_i64(h, NVS_KEY_EPOCH, &epoch);
        nvs_close(h);
        if (r1 == ESP_OK && r2 == ESP_OK && r3 == ESP_OK && inr > 0 && usd > 0) {
            loaded.inr_per_thb_e6 = inr;
            loaded.usd_per_thb_e6 = usd;
            loaded.fetched_epoch = (r4 == ESP_OK && epoch > 0) ? epoch : 0;
            loaded.valid = true;
        }
    }

    portENTER_CRITICAL(&s_rate_lock);
    if (!s_nvs_loaded) {
        s_nvs_loaded = true;
        if (loaded.valid && !s_rates.valid) {
            s_rates = loaded;
            s_rate_gen++;
        }
    }
    portEXIT_CRITICAL(&s_rate_lock);
}

static void nvs_save_rates(const muse_curr_rates_t *r)
{
    if (!r || !r->valid) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(MUSE_CURR_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open failed");
        return;
    }
    esp_err_t rc = nvs_set_i64(h, NVS_KEY_INR_E6, r->inr_per_thb_e6);
    if (rc == ESP_OK) rc = nvs_set_i64(h, NVS_KEY_USD_E6, r->usd_per_thb_e6);
    if (rc == ESP_OK) rc = nvs_set_str(h, NVS_KEY_DATE, r->date);
    if (rc == ESP_OK) rc = nvs_set_i64(h, NVS_KEY_EPOCH, r->fetched_epoch);
    if (rc == ESP_OK) rc = nvs_commit(h);
    nvs_close(h);
    if (rc != ESP_OK) {
        ESP_LOGW(TAG, "nvs save failed (%s)", esp_err_to_name(rc));
    }
}

static bool fetch_rates_https(char *buf, size_t cap, size_t *out_len, char *err, size_t err_cap)
{
    esp_http_client_config_t cfg = {
        .url = MUSE_CURR_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "WaveCharm/1",
        .timeout_ms = PAM_FX_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        snprintf(err, err_cap, "no mem");
        return false;
    }

    bool ok = false;
    esp_err_t rc = esp_http_client_open(client, 0);
    if (rc != ESP_OK) {
        snprintf(err, err_cap, "network err");
        goto done;
    }
    if (esp_http_client_fetch_headers(client) < 0) {
        snprintf(err, err_cap, "no response");
        goto done;
    }
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        snprintf(err, err_cap, "HTTP %d", status);
        goto done;
    }

    size_t got = 0;
    for (;;) {
        if (got >= cap) {
            char probe;
            int extra = esp_http_client_read(client, &probe, 1);
            if (extra > 0) {
                snprintf(err, err_cap, "too large");
                goto done;
            }
            if (extra == 0) break;
            if (extra != -ESP_ERR_HTTP_EAGAIN) {
                snprintf(err, err_cap, "read err");
                goto done;
            }
            continue;
        }
        int n = esp_http_client_read(client, buf + got, (int)(cap - got));
        if (n > 0) {
            got += (size_t)n;
        } else if (n == 0) {
            break;
        } else if (n != -ESP_ERR_HTTP_EAGAIN) {
            snprintf(err, err_cap, "read err");
            goto done;
        }
    }
    if (!esp_http_client_is_complete_data_received(client)) {
        snprintf(err, err_cap, "truncated");
        goto done;
    }
    *out_len = got;
    ok = true;
    ESP_LOGI(TAG, "fx fetch ok (http=%d, bytes=%u)", status, (unsigned)got);

done:
    esp_http_client_cleanup(client);
    return ok;
}

static void fx_fetch_task(void *arg)
{
    (void)arg;
    char *buf = malloc(MUSE_CURR_JSON_MAX + 1);
    char err[40] = "no mem";
    bool ok = false;
    muse_curr_rates_t parsed;
    memset(&parsed, 0, sizeof(parsed));

    if (buf) {
        size_t len = 0;
        if (fetch_rates_https(buf, MUSE_CURR_JSON_MAX, &len, err, sizeof(err))) {
            buf[len] = '\0';
            int64_t now_s = now_unix_s();
            if (muse_curr_parse_frankfurter(buf, len, now_s, &parsed, err, sizeof(err))) {
                ok = true;
            } else {
                ESP_LOGW(TAG, "fx parse rejected: %s", err);
            }
        } else {
            ESP_LOGW(TAG, "fx fetch failed: %s", err);
        }
        free(buf);
    }

    if (ok) {
        nvs_save_rates(&parsed);
    }

    portENTER_CRITICAL(&s_rate_lock);
    s_fetching = false;
    if (ok) {
        s_rates = parsed;
        s_fetch_err[0] = '\0';
    } else {
        snprintf(s_fetch_err, sizeof(s_fetch_err), "%s", err);
    }
    s_rate_gen++;
    portEXIT_CRITICAL(&s_rate_lock);

    vTaskDelete(NULL);
}

/* Fetch latest rates on EVERY open and explicit Refresh when Wi-Fi is up (single-flight). */
static void start_fetch_if_online(void)
{
    bool wifi = muse_wifi_connected();
    bool start = false;

    portENTER_CRITICAL(&s_rate_lock);
    if (muse_curr_should_fetch_on_open(wifi, s_fetching)) {
        s_fetching = true;
        s_fetch_err[0] = '\0';
        s_rate_gen++;
        start = true;
    }
    portEXIT_CRITICAL(&s_rate_lock);

    if (!start) {
        return;
    }
    if (xTaskCreate(fx_fetch_task, "pam_fx", PAM_FX_STACK_BYTES, NULL, 4, NULL) != pdPASS) {
        portENTER_CRITICAL(&s_rate_lock);
        s_fetching = false;
        snprintf(s_fetch_err, sizeof(s_fetch_err), "task err");
        s_rate_gen++;
        portEXIT_CRITICAL(&s_rate_lock);
    }
}

/* ---------- Apps menu page ---------- */

static lv_obj_t *make_app_card(lv_obj_t *parent, int y, uint32_t badge_hex,
                               const char *badge_text, const char *title,
                               const char *subtitle, lv_event_cb_t cb)
{
    lv_obj_t *c = lv_button_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_pos(c, MUSE_PAM_APPS_CARD_X, y);
    lv_obj_set_size(c, MUSE_PAM_APPS_CARD_W, MUSE_PAM_APPS_CARD_H);
    lv_obj_set_style_radius(c, 22, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(MUSE_PAM_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(MUSE_PAM_COLOR_KEY_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *badge = lv_obj_create(c);
    lv_obj_remove_style_all(badge);
    lv_obj_set_size(badge, 56, 56);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(badge_hex), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_align(badge, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *bl = lv_label_create(badge);
    lv_obj_set_style_text_font(bl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(bl, lv_color_hex(0xffffff), 0);
    lv_label_set_text_static(bl, badge_text);
    lv_obj_center(bl);

    lv_obj_t *t = lv_label_create(c);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(MUSE_PAM_COLOR_TEXT), 0);
    lv_label_set_text_static(t, title);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 84, -12);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *sub = lv_label_create(c);
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(MUSE_PAM_COLOR_DIM), 0);
    lv_label_set_text_static(sub, subtitle);
    lv_obj_align(sub, LV_ALIGN_LEFT_MID, 84, 14);
    lv_obj_remove_flag(sub, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *chev = lv_label_create(c);
    lv_obj_set_style_text_font(chev, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(chev, lv_color_hex(MUSE_PAM_COLOR_DIM), 0);
    lv_label_set_text_static(chev, LV_SYMBOL_RIGHT);
    lv_obj_align(chev, LV_ALIGN_RIGHT_MID, -16, 0);
    lv_obj_remove_flag(chev, LV_OBJ_FLAG_CLICKABLE);

    if (cb) {
        lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, NULL);
    }
    return c;
}

lv_obj_t *muse_pam_apps_ui_build_menu(lv_obj_t *tile,
                                      lv_event_cb_t on_back,
                                      lv_event_cb_t on_gesture,
                                      lv_event_cb_t on_open_calc,
                                      lv_event_cb_t on_open_currency)
{
    lv_obj_t *p = make_base_page(tile, "APPS",
                                 MUSE_PAM_APPS_TITLE_X, MUSE_PAM_APPS_TITLE_Y,
                                 MUSE_PAM_APPS_TITLE_W, MUSE_PAM_APPS_TITLE_H,
                                 on_back, on_gesture);
    make_app_card(p, MUSE_PAM_APPS_CARD0_Y, MUSE_PAM_COLOR_KEY_EQ,
                  "( )", "Calculator", "Brackets & arithmetic", on_open_calc);
    make_app_card(p, MUSE_PAM_APPS_CARD1_Y, MUSE_PAM_COLOR_KEY_OP,
                  "FX", "Currency", "INR / USD / THB", on_open_currency);
    return p;
}

/* ---------- Calculator page (4x5 bracket keypad via lv_buttonmatrix) ---------- */

static void refresh_calc_ui(void)
{
    if (!s_calc_disp_lbl || !s_calc_expr_lbl) {
        return;
    }
    const char *expr = muse_calc_expr_line(&s_calc);
    const char *disp = muse_calc_display(&s_calc);
    const lv_font_t *f = fit_result_font(disp, MUSE_PAM_CALC_DISP_W, true);
    lv_obj_set_style_text_font(s_calc_disp_lbl, f, 0);
    lv_obj_set_style_text_color(s_calc_disp_lbl,
                                lv_color_hex(s_calc.error ? MUSE_PAM_COLOR_WARN : MUSE_PAM_COLOR_TEXT), 0);
    lv_label_set_text(s_calc_expr_lbl, expr);
    lv_label_set_text(s_calc_disp_lbl, disp);
}

static void on_calc_bm_key(lv_event_t *e)
{
    lv_obj_t *bm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(bm);
    if (id > (uint32_t)MUSE_CALC_KEY_EQ) {
        return;
    }
    muse_calc_press(&s_calc, (muse_calc_key_t)id);
    refresh_calc_ui();
}

lv_obj_t *muse_pam_apps_ui_build_calc(lv_obj_t *tile,
                                      lv_event_cb_t on_back,
                                      lv_event_cb_t on_gesture)
{
    if (!s_calc_ready) {
        muse_calc_init(&s_calc);
        s_calc_ready = true;
    }
    lv_obj_t *p = make_base_page(tile, "CALC",
                                 MUSE_PAM_SUB_TITLE_X, MUSE_PAM_SUB_TITLE_Y,
                                 MUSE_PAM_SUB_TITLE_W, MUSE_PAM_SUB_TITLE_H,
                                 on_back, on_gesture);

    s_calc_expr_lbl = lv_label_create(p);
    lv_obj_set_pos(s_calc_expr_lbl, MUSE_PAM_CALC_EXPR_X, MUSE_PAM_CALC_EXPR_Y);
    lv_obj_set_size(s_calc_expr_lbl, MUSE_PAM_CALC_EXPR_W, MUSE_PAM_CALC_EXPR_H);
    lv_obj_set_style_text_font(s_calc_expr_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_calc_expr_lbl, lv_color_hex(MUSE_PAM_COLOR_DIM), 0);
    lv_obj_set_style_text_align(s_calc_expr_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_calc_expr_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_calc_disp_lbl = lv_label_create(p);
    lv_obj_set_pos(s_calc_disp_lbl, MUSE_PAM_CALC_DISP_X, MUSE_PAM_CALC_DISP_Y);
    lv_obj_set_size(s_calc_disp_lbl, MUSE_PAM_CALC_DISP_W, MUSE_PAM_CALC_DISP_H);
    lv_obj_set_style_text_font(s_calc_disp_lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_calc_disp_lbl, lv_color_hex(MUSE_PAM_COLOR_TEXT), 0);
    lv_obj_set_style_text_align(s_calc_disp_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_calc_disp_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);

    lv_obj_t *div = lv_obj_create(p);
    lv_obj_remove_style_all(div);
    lv_obj_set_pos(div, MUSE_PAM_CALC_DIV_X, MUSE_PAM_CALC_DIV_Y);
    lv_obj_set_size(div, MUSE_PAM_CALC_DIV_W, 1);
    lv_obj_set_style_bg_color(div, lv_color_hex(MUSE_PAM_COLOR_DIV), 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);

    static const char *const CALC_MAP[] = {
        "C", "(", ")", "/", "\n",
        "7", "8", "9", "x", "\n",
        "4", "5", "6", "-", "\n",
        "1", "2", "3", "+", "\n",
        LV_SYMBOL_BACKSPACE, "0", ".", "=", ""
    };
    static const pam_btn_style_t CALC_STYLES[MUSE_PAM_CALC_KEY_ROWS * MUSE_PAM_KEY_COLS] = {
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_WARN, &lv_font_montserrat_18 }, /* C */
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* ( */
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* ) */
        { MUSE_PAM_COLOR_KEY_OP,  0xffffff,            &lv_font_montserrat_20 }, /* / */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 7 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 8 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 9 */
        { MUSE_PAM_COLOR_KEY_OP,  0xffffff,            &lv_font_montserrat_20 }, /* x */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 4 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 5 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 6 */
        { MUSE_PAM_COLOR_KEY_OP,  0xffffff,            &lv_font_montserrat_20 }, /* - */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 1 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 2 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 3 */
        { MUSE_PAM_COLOR_KEY_OP,  0xffffff,            &lv_font_montserrat_20 }, /* + */
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_16 }, /* DEL */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 0 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* . */
        { MUSE_PAM_COLOR_KEY_EQ,  0xffffff,            &lv_font_montserrat_20 }, /* = */
    };
    static const pam_bm_ctx_t CALC_CTX = {
        .count = MUSE_PAM_CALC_KEY_ROWS * MUSE_PAM_KEY_COLS,
        .styles = CALC_STYLES,
    };

    build_shared_buttonmatrix(p, MUSE_PAM_CALC_KEYPAD_Y, MUSE_PAM_CALC_KEYPAD_H,
                              CALC_MAP, &CALC_CTX, on_calc_bm_key);
    refresh_calc_ui();
    return p;
}

void muse_pam_apps_ui_on_drop_calc(void)
{
    s_calc_expr_lbl = NULL;
    s_calc_disp_lbl = NULL;
}

/* ---------- Currency page (dual lv_roller + 4x4 lv_buttonmatrix) ---------- */

static void refresh_curr_ui(void)
{
    if (!s_curr_res_lbl) {
        return;
    }

    muse_curr_rates_t r;
    bool fetching;
    char err[40];
    uint32_t gen;
    portENTER_CRITICAL(&s_rate_lock);
    r = s_rates;
    fetching = s_fetching;
    snprintf(err, sizeof(err), "%s", s_fetch_err);
    gen = s_rate_gen;
    portEXIT_CRITICAL(&s_rate_lock);

    bool wifi = muse_wifi_connected();
    int64_t now_s = now_unix_s();
    s_curr_shown_gen = gen;
    s_curr_shown_fetching = fetching;
    s_curr_shown_wifi = wifi;
    s_curr_shown_min = now_s / 60;

    char amt_fmt[32], amt_line[48];
    muse_curr_format_entry(s_curr.amount, amt_fmt, sizeof(amt_fmt));
    snprintf(amt_line, sizeof(amt_line), "%s %s =", amt_fmt, muse_curr_code_name(s_curr.from));
    lv_label_set_text(s_curr_amt_lbl, amt_line);

    char res_line[48];
    double converted = 0.0;
    if (muse_curr_convert(&s_curr, &r, &converted)) {
        char mfmt[32];
        muse_curr_format_money(converted, 2, mfmt, sizeof(mfmt));
        snprintf(res_line, sizeof(res_line), "%s %s", mfmt, muse_curr_code_name(s_curr.to));
        lv_obj_set_style_text_color(s_curr_res_lbl, lv_color_hex(MUSE_PAM_COLOR_TEXT), 0);
    } else {
        snprintf(res_line, sizeof(res_line), "-- %s", muse_curr_code_name(s_curr.to));
        lv_obj_set_style_text_color(s_curr_res_lbl, lv_color_hex(MUSE_PAM_COLOR_DIM), 0);
    }
    const lv_font_t *rf = fit_result_font(res_line, MUSE_PAM_CURR_RES_W, false);
    lv_obj_set_style_text_font(s_curr_res_lbl, rf, 0);
    lv_label_set_text(s_curr_res_lbl, res_line);

    char rate_line[48];
    if (muse_curr_format_rate_line(&r, s_curr.from, s_curr.to, rate_line, sizeof(rate_line))) {
        lv_obj_set_style_text_color(s_curr_rate_lbl, lv_color_hex(MUSE_PAM_COLOR_ACCENT), 0);
        lv_label_set_text(s_curr_rate_lbl, rate_line);
    } else {
        lv_obj_set_style_text_color(s_curr_rate_lbl, lv_color_hex(MUSE_PAM_COLOR_WARN), 0);
        lv_label_set_text_static(s_curr_rate_lbl, "No rate loaded");
    }

    char status_line[64];
    muse_curr_format_status(&r, now_s, wifi, fetching, err, status_line, sizeof(status_line));
    lv_label_set_text(s_curr_date_lbl, status_line);
}

static void sync_rollers(bool animate)
{
    lv_anim_enable_t anim = animate ? LV_ANIM_ON : LV_ANIM_OFF;
    if (s_curr_from_roller) {
        lv_roller_set_selected(s_curr_from_roller, (uint32_t)s_curr.from, anim);
    }
    if (s_curr_to_roller) {
        lv_roller_set_selected(s_curr_to_roller, (uint32_t)s_curr.to, anim);
    }
}

static void on_roller_changed(lv_event_t *e)
{
    lv_obj_t *r = lv_event_get_target(e);
    uint32_t sel = lv_roller_get_selected(r);
    if (r == s_curr_from_roller) {
        muse_curr_set_from(&s_curr, (muse_curr_code_t)sel);
    } else if (r == s_curr_to_roller) {
        muse_curr_set_to(&s_curr, (muse_curr_code_t)sel);
    }
    refresh_curr_ui();
}

static void on_curr_swap(lv_event_t *e)
{
    (void)e;
    muse_curr_swap(&s_curr);
    sync_rollers(true);
    refresh_curr_ui();
}

static void on_curr_bm_key(lv_event_t *e)
{
    lv_obj_t *bm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(bm);
    if (id > (uint32_t)MUSE_CURR_KEY_REFRESH) {
        return;
    }
    if (id == (uint32_t)MUSE_CURR_KEY_REFRESH) {
        start_fetch_if_online();
        refresh_curr_ui();
        return;
    }
    if (id == (uint32_t)MUSE_CURR_KEY_SWAP) {
        on_curr_swap(NULL);
        return;
    }
    muse_curr_press(&s_curr, (muse_curr_key_t)id);
    refresh_curr_ui();
}

static lv_obj_t *make_currency_roller(lv_obj_t *parent, int x, muse_curr_code_t initial)
{
    lv_obj_t *r = lv_roller_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_pos(r, x, MUSE_PAM_CURR_ROLLER_Y);
    lv_obj_set_size(r, MUSE_PAM_CURR_ROLLER_W, MUSE_PAM_CURR_ROLLER_H);

    lv_obj_set_style_bg_color(r, lv_color_hex(MUSE_PAM_COLOR_SURFACE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(r, 14, LV_PART_MAIN);
    lv_obj_set_style_text_font(r, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(r, lv_color_hex(MUSE_PAM_COLOR_DIM), LV_PART_MAIN);
    lv_obj_set_style_text_opa(r, 160, LV_PART_MAIN);
    lv_obj_set_style_text_align(r, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_line_space(r, 8, LV_PART_MAIN);

    lv_obj_set_style_bg_color(r, lv_color_hex(MUSE_PAM_COLOR_ROLLER_SEL), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_set_style_text_font(r, &lv_font_montserrat_18, LV_PART_SELECTED);
    lv_obj_set_style_text_color(r, lv_color_hex(MUSE_PAM_COLOR_TEXT), LV_PART_SELECTED);
    lv_obj_set_style_text_opa(r, LV_OPA_COVER, LV_PART_SELECTED);

    /* Infinite mode keeps both other currencies visible above and below. */
    lv_roller_set_options(r, MUSE_CURR_ROLLER_OPTIONS, LV_ROLLER_MODE_INFINITE);
    lv_roller_set_visible_row_count(r, 3);
    lv_roller_set_selected(r, (uint32_t)initial, LV_ANIM_OFF);

    /* Do not bubble gesture events out of the roller to prevent fighting swipe-back. */
    lv_obj_remove_flag(r, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(r, on_roller_changed, LV_EVENT_VALUE_CHANGED, NULL);
    return r;
}

lv_obj_t *muse_pam_apps_ui_build_currency(lv_obj_t *tile,
                                          lv_event_cb_t on_back,
                                          lv_event_cb_t on_gesture)
{
    if (!s_curr_ready) {
        muse_curr_init(&s_curr);
        s_curr_ready = true;
    }
    nvs_load_once();

    lv_obj_t *p = make_base_page(tile, "CURRENCY",
                                 MUSE_PAM_SUB_TITLE_X, MUSE_PAM_SUB_TITLE_Y,
                                 MUSE_PAM_SUB_TITLE_W, MUSE_PAM_CURR_TITLE_H,
                                 on_back, on_gesture);

    s_curr_amt_lbl = lv_label_create(p);
    lv_obj_set_pos(s_curr_amt_lbl, MUSE_PAM_CURR_AMT_X, MUSE_PAM_CURR_AMT_Y);
    lv_obj_set_size(s_curr_amt_lbl, MUSE_PAM_CURR_AMT_W, MUSE_PAM_CURR_AMT_H);
    lv_obj_set_style_text_font(s_curr_amt_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_curr_amt_lbl, lv_color_hex(MUSE_PAM_COLOR_DIM), 0);
    lv_obj_set_style_text_align(s_curr_amt_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_curr_amt_lbl, LV_LABEL_LONG_CLIP);

    s_curr_res_lbl = lv_label_create(p);
    lv_obj_set_pos(s_curr_res_lbl, MUSE_PAM_CURR_RES_X, MUSE_PAM_CURR_RES_Y);
    lv_obj_set_size(s_curr_res_lbl, MUSE_PAM_CURR_RES_W, MUSE_PAM_CURR_RES_H);
    lv_obj_set_style_text_font(s_curr_res_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_curr_res_lbl, lv_color_hex(MUSE_PAM_COLOR_TEXT), 0);
    lv_obj_set_style_text_align(s_curr_res_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_curr_res_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);

    /* Symmetric scrolling selectors (lv_roller) + centered Swap button */
    s_curr_from_roller = make_currency_roller(p, MUSE_PAM_CURR_FROM_X, s_curr.from);
    s_curr_to_roller = make_currency_roller(p, MUSE_PAM_CURR_TO_X, s_curr.to);

    lv_obj_t *swap = lv_button_create(p);
    lv_obj_remove_style_all(swap);
    lv_obj_set_pos(swap, MUSE_PAM_CURR_SWAP_X, MUSE_PAM_CURR_SWAP_Y);
    lv_obj_set_size(swap, MUSE_PAM_CURR_SWAP_W, MUSE_PAM_CURR_SWAP_H);
    lv_obj_set_style_radius(swap, 12, 0);
    lv_obj_set_style_bg_color(swap, lv_color_hex(MUSE_PAM_COLOR_KEY_OP), 0);
    lv_obj_set_style_bg_color(swap, lv_color_hex(MUSE_PAM_COLOR_KEY_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(swap, LV_OPA_COVER, 0);
    lv_obj_remove_flag(swap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *sl = lv_label_create(swap);
    lv_obj_set_style_text_font(sl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(sl, lv_color_hex(0xffffff), 0);
    lv_label_set_text_static(sl, LV_SYMBOL_SHUFFLE);
    lv_obj_center(sl);
    lv_obj_add_event_cb(swap, on_curr_swap, LV_EVENT_CLICKED, NULL);

    static const char *const CURR_MAP[] = {
        "7", "8", "9", "C", "\n",
        "4", "5", "6", LV_SYMBOL_BACKSPACE, "\n",
        "1", "2", "3", "00", "\n",
        "0", ".", LV_SYMBOL_SHUFFLE, LV_SYMBOL_REFRESH, ""
    };
    static const pam_btn_style_t CURR_STYLES[MUSE_PAM_CURR_KEY_ROWS * MUSE_PAM_KEY_COLS] = {
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 7 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 8 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 9 */
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_WARN, &lv_font_montserrat_18 }, /* C */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 4 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 5 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 6 */
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_16 }, /* DEL */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 1 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 2 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 3 */
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_18 }, /* 00 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* 0 */
        { MUSE_PAM_COLOR_KEY_NUM, MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_20 }, /* . */
        { MUSE_PAM_COLOR_KEY_FN,  MUSE_PAM_COLOR_TEXT, &lv_font_montserrat_16 }, /* SWAP */
        { MUSE_PAM_COLOR_KEY_OP,  0xffffff,            &lv_font_montserrat_16 }, /* REF */
    };
    static const pam_bm_ctx_t CURR_CTX = {
        .count = MUSE_PAM_CURR_KEY_ROWS * MUSE_PAM_KEY_COLS,
        .styles = CURR_STYLES,
    };

    build_shared_buttonmatrix(p, MUSE_PAM_CURR_KEYPAD_Y, MUSE_PAM_CURR_KEYPAD_H,
                              CURR_MAP, &CURR_CTX, on_curr_bm_key);

    s_curr_rate_lbl = lv_label_create(p);
    lv_obj_set_pos(s_curr_rate_lbl, MUSE_PAM_CURR_RATE_X, MUSE_PAM_CURR_RATE_Y);
    lv_obj_set_size(s_curr_rate_lbl, MUSE_PAM_CURR_RATE_W, MUSE_PAM_CURR_RATE_H);
    lv_obj_set_style_text_font(s_curr_rate_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_curr_rate_lbl, lv_color_hex(MUSE_PAM_COLOR_ACCENT), 0);
    lv_obj_set_style_text_align(s_curr_rate_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_curr_rate_lbl, LV_LABEL_LONG_CLIP);

    s_curr_date_lbl = lv_label_create(p);
    lv_obj_set_pos(s_curr_date_lbl, MUSE_PAM_CURR_DATE_X, MUSE_PAM_CURR_DATE_Y);
    lv_obj_set_size(s_curr_date_lbl, MUSE_PAM_CURR_DATE_W, MUSE_PAM_CURR_DATE_H);
    lv_obj_set_style_text_font(s_curr_date_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_curr_date_lbl, lv_color_hex(MUSE_PAM_COLOR_DIM), 0);
    lv_obj_set_style_text_align(s_curr_date_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_curr_date_lbl, LV_LABEL_LONG_CLIP);

    /* Fetch latest rates every time Currency opens (when Wi-Fi is connected). */
    start_fetch_if_online();
    refresh_curr_ui();
    return p;
}

void muse_pam_apps_ui_tick_currency(void)
{
    if (!s_curr_res_lbl) {
        return;
    }
    uint32_t gen;
    bool fetching;
    portENTER_CRITICAL(&s_rate_lock);
    gen = s_rate_gen;
    fetching = s_fetching;
    portEXIT_CRITICAL(&s_rate_lock);

    bool wifi = muse_wifi_connected();
    int64_t now_min = now_unix_s() / 60;
    if (gen != s_curr_shown_gen || fetching != s_curr_shown_fetching ||
        wifi != s_curr_shown_wifi || now_min != s_curr_shown_min) {
        refresh_curr_ui();
    }
}

void muse_pam_apps_ui_on_drop_currency(void)
{
    s_curr_amt_lbl = NULL;
    s_curr_res_lbl = NULL;
    s_curr_from_roller = NULL;
    s_curr_to_roller = NULL;
    s_curr_rate_lbl = NULL;
    s_curr_date_lbl = NULL;
}

#endif /* CONFIG_MUSE_PAM_BUILTIN_APPS */
