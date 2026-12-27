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

#include "pam_ota.h"

#if CONFIG_MUSE_PAM_OTA

#include "pam_ota_core.h"
#include "ota.h"
#include "wifi_mgr.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "pam.ota";

#define PAM_OTA_CHECK_TIMEOUT_MS   10000
#define PAM_OTA_CHECK_DEADLINE_MS  30000
#define PAM_OTA_MAX_REDIRECTS      5
#define PAM_OTA_CHECK_STACK_BYTES  12288

#ifndef ESP_ERR_HTTP_REDIRECT_DOWNGRADE
#error "Pam OTA needs ESP-IDF v6.0.3 or later (ESP_ERR_HTTP_REDIRECT_DOWNGRADE)"
#endif

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static muse_pam_ota_status_t s_status = {
    .state = MUSE_PAM_OTA_IDLE,
    .progress_pct = -1,
};
static pam_ota_manifest_t s_manifest;
static bool s_have_manifest;

static bool is_https(const char *url) {
    return url && strncasecmp(url, "https://", 8) == 0;
}

static bool request_is_https(esp_http_client_handle_t client) {
    char url[16];
    return esp_http_client_get_url(client, url, sizeof(url)) == ESP_OK && is_https(url);
}

static void copy_running_version(char out[33]) {
    const char *v = esp_app_get_description()->version;
    strlcpy(out, v ? v : "", 33);
}

static void set_state_locked(muse_pam_ota_state_t st, int pct,
                             const char *avail, const char *detail) {
    s_status.state = st;
    s_status.progress_pct = pct;
    copy_running_version(s_status.running_version);
    if (avail) strlcpy(s_status.available_version, avail, sizeof(s_status.available_version));
    if (detail) strlcpy(s_status.detail, detail, sizeof(s_status.detail));
}

void pam_ota_status(muse_pam_ota_status_t *out) {
    if (!out) return;
    portENTER_CRITICAL(&s_lock);
    if (!s_status.running_version[0]) {
        copy_running_version(s_status.running_version);
    }
    *out = s_status;
    portEXIT_CRITICAL(&s_lock);
}

typedef struct {
    bool left_https;
    bool location_seen;
    bool location_https;
    int64_t deadline_us;
} check_http_ctx_t;

static esp_err_t check_http_event(esp_http_client_event_t *evt) {
    check_http_ctx_t *ctx = (check_http_ctx_t *)evt->user_data;
    if (!ctx) return ESP_OK;
    if (evt->event_id == HTTP_EVENT_HEADERS_SENT) {
        ctx->location_seen = false;
        ctx->location_https = false;
    } else if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key &&
               strcasecmp(evt->header_key, "Location") == 0) {
        ctx->location_https = !ctx->location_seen && is_https(evt->header_value);
        ctx->location_seen = true;
    }
    return ESP_OK;
}

static bool fetch_manifest(char *buf, size_t cap, size_t *out_len, char *err, size_t err_cap) {
    check_http_ctx_t ctx = {
        .deadline_us = esp_timer_get_time() + PAM_OTA_CHECK_DEADLINE_MS * 1000LL,
    };
    char running[33];
    copy_running_version(running);
    char ua[64];
    snprintf(ua, sizeof(ua), "WaveCharm/%s", running);

    esp_http_client_config_t cfg = {
        .url = PAM_OTA_MANIFEST_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = ua,
        .timeout_ms = PAM_OTA_CHECK_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .buffer_size_tx = 2048,
        .event_handler = check_http_event,
        .user_data = &ctx,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        snprintf(err, err_cap, "Out of memory");
        return false;
    }

    bool ok = false;
    int status = 0;
    for (int hops = 0;; hops++) {
        int64_t left_ms = (ctx.deadline_us - esp_timer_get_time()) / 1000;
        if (left_ms <= 0) {
            snprintf(err, err_cap, "Check timed out");
            goto done;
        }
        esp_http_client_set_timeout_ms(client, left_ms < PAM_OTA_CHECK_TIMEOUT_MS ? (int)left_ms : PAM_OTA_CHECK_TIMEOUT_MS);
        esp_err_t rc = esp_http_client_open(client, 0);
        if (rc != ESP_OK) {
            snprintf(err, err_cap, "Network error (%s)", esp_err_to_name(rc));
            goto done;
        }
        if (esp_http_client_fetch_headers(client) < 0) {
            snprintf(err, err_cap, "No response from server");
            goto done;
        }
        status = esp_http_client_get_status_code(client);
        bool is_redir = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        if (!is_redir) break;
        if (hops >= PAM_OTA_MAX_REDIRECTS) {
            snprintf(err, err_cap, "Too many redirects");
            goto done;
        }
        if (!ctx.location_seen || !ctx.location_https) {
            esp_http_client_close(client);
            snprintf(err, err_cap, "Refused non-HTTPS redirect");
            goto done;
        }
        rc = esp_http_client_set_redirection(client);
        esp_http_client_close(client);
        esp_http_client_clear_response_buffer(client);
        if (rc == ESP_ERR_HTTP_REDIRECT_DOWNGRADE || (rc == ESP_OK && !request_is_https(client))) {
            snprintf(err, err_cap, "Refused non-HTTPS redirect");
            goto done;
        }
        if (rc != ESP_OK) {
            snprintf(err, err_cap, "Redirect failed");
            goto done;
        }
    }

    if (status != 200) {
        snprintf(err, err_cap, "HTTP %d", status);
        goto done;
    }

    size_t got = 0;
    for (;;) {
        int64_t left_ms = (ctx.deadline_us - esp_timer_get_time()) / 1000;
        if (left_ms <= 0) {
            snprintf(err, err_cap, "Check timed out");
            goto done;
        }
        esp_http_client_set_timeout_ms(client, left_ms < PAM_OTA_CHECK_TIMEOUT_MS ? (int)left_ms : PAM_OTA_CHECK_TIMEOUT_MS);
        /* Read up to cap + 1 bytes so we detect oversize manifests cleanly. */
        char probe[1];
        if (got >= cap) {
            int extra = esp_http_client_read(client, probe, 1);
            if (extra > 0) {
                snprintf(err, err_cap, "Manifest too large");
                goto done;
            }
            if (extra == 0) break;
            if (extra != -ESP_ERR_HTTP_EAGAIN) {
                snprintf(err, err_cap, "Manifest read failed");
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
            snprintf(err, err_cap, "Manifest read failed");
            goto done;
        }
    }
    if (!esp_http_client_is_complete_data_received(client)) {
        snprintf(err, err_cap, "Manifest truncated");
        goto done;
    }
    *out_len = got;
    ok = true;

done:
    esp_http_client_cleanup(client);
    return ok;
}

static void check_task(void *arg) {
    (void)arg;
    char *buf = malloc(PAM_OTA_MANIFEST_MAX_BYTES + 1);
    char err[96] = "Out of memory";
    if (!buf) {
        portENTER_CRITICAL(&s_lock);
        s_have_manifest = false;
        set_state_locked(MUSE_PAM_OTA_ERROR, -1, "", err);
        portEXIT_CRITICAL(&s_lock);
        vTaskDelete(NULL);
        return;
    }

    size_t len = 0;
    if (!fetch_manifest(buf, PAM_OTA_MANIFEST_MAX_BYTES, &len, err, sizeof(err))) {
        ESP_LOGW(TAG, "manifest fetch failed: %s", err);
        free(buf);
        portENTER_CRITICAL(&s_lock);
        s_have_manifest = false;
        set_state_locked(MUSE_PAM_OTA_ERROR, -1, "", err);
        portEXIT_CRITICAL(&s_lock);
        vTaskDelete(NULL);
        return;
    }
    buf[len] = '\0';

    pam_ota_manifest_t parsed;
    if (!pam_ota_parse_manifest(buf, len, CONFIG_MUSE_DEVICE_MODEL_ID,
                                PAM_OTA_MAX_SLOT_BYTES, &parsed, err, sizeof(err))) {
        ESP_LOGW(TAG, "manifest rejected: %s", err);
        free(buf);
        portENTER_CRITICAL(&s_lock);
        s_have_manifest = false;
        set_state_locked(MUSE_PAM_OTA_ERROR, -1, "", err);
        portEXIT_CRITICAL(&s_lock);
        vTaskDelete(NULL);
        return;
    }
    free(buf);

    char running[33];
    copy_running_version(running);
    if (!pam_ota_version_is_newer(parsed.version, running)) {
        ESP_LOGI(TAG, "up to date (running=%s, latest=%s)", running, parsed.version);
        portENTER_CRITICAL(&s_lock);
        s_have_manifest = false;
        set_state_locked(MUSE_PAM_OTA_UP_TO_DATE, -1, parsed.version, "");
        portEXIT_CRITICAL(&s_lock);
    } else {
        ESP_LOGI(TAG, "update available: %s -> %s (%u bytes)",
                 running, parsed.version, (unsigned)parsed.size);
        portENTER_CRITICAL(&s_lock);
        s_manifest = parsed;
        s_have_manifest = true;
        set_state_locked(MUSE_PAM_OTA_AVAILABLE, -1, parsed.version, "");
        portEXIT_CRITICAL(&s_lock);
    }
    vTaskDelete(NULL);
}

bool pam_ota_check(void) {
    if (!wifi_mgr_is_connected()) {
        portENTER_CRITICAL(&s_lock);
        if (s_status.state != MUSE_PAM_OTA_DOWNLOADING && s_status.state != MUSE_PAM_OTA_REBOOTING) {
            s_have_manifest = false;
            set_state_locked(MUSE_PAM_OTA_ERROR, -1, "", "No Wi-Fi");
        }
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    if (s_status.state == MUSE_PAM_OTA_CHECKING ||
        s_status.state == MUSE_PAM_OTA_DOWNLOADING ||
        s_status.state == MUSE_PAM_OTA_REBOOTING) {
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    s_have_manifest = false;
    set_state_locked(MUSE_PAM_OTA_CHECKING, -1, "", "");
    portEXIT_CRITICAL(&s_lock);

    if (xTaskCreate(check_task, "pam_ota_chk", PAM_OTA_CHECK_STACK_BYTES, NULL, 4, NULL) != pdPASS) {
        portENTER_CRITICAL(&s_lock);
        set_state_locked(MUSE_PAM_OTA_ERROR, -1, "", "Could not start check");
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    return true;
}

static void on_ota_progress(size_t done, size_t total, void *user) {
    (void)user;
    int pct = -1;
    if (total > 0) {
        uint64_t p = ((uint64_t)done * 100u) / (uint64_t)total;
        pct = p > 100u ? 100 : (int)p;
    }
    portENTER_CRITICAL(&s_lock);
    if (s_status.state == MUSE_PAM_OTA_DOWNLOADING) {
        s_status.progress_pct = pct;
    }
    portEXIT_CRITICAL(&s_lock);
}

static void on_ota_status(const ota_event_t *ev, void *user) {
    (void)user;
    portENTER_CRITICAL(&s_lock);
    if (ev->result == OTA_RESULT_APPLIED) {
        set_state_locked(MUSE_PAM_OTA_REBOOTING, 100, s_manifest.version, "");
    } else if (ev->result == OTA_RESULT_SKIPPED) {
        s_have_manifest = false;
        set_state_locked(MUSE_PAM_OTA_UP_TO_DATE, -1, s_manifest.version, ev->detail ? ev->detail : "");
    } else {
        set_state_locked(MUSE_PAM_OTA_ERROR, -1, s_manifest.version,
                         ev->detail && ev->detail[0] ? ev->detail : "Update failed");
    }
    portEXIT_CRITICAL(&s_lock);
}

bool pam_ota_install(void) {
    if (!wifi_mgr_is_connected()) {
        portENTER_CRITICAL(&s_lock);
        if (s_status.state == MUSE_PAM_OTA_AVAILABLE) {
            set_state_locked(MUSE_PAM_OTA_ERROR, -1, s_manifest.version, "No Wi-Fi");
        }
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    pam_ota_manifest_t m;
    portENTER_CRITICAL(&s_lock);
    if (s_status.state != MUSE_PAM_OTA_AVAILABLE || !s_have_manifest) {
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    m = s_manifest;
    set_state_locked(MUSE_PAM_OTA_DOWNLOADING, 0, m.version, "");
    portEXIT_CRITICAL(&s_lock);

    if (!pam_ota_url_allowed(m.url)) {
        portENTER_CRITICAL(&s_lock);
        s_have_manifest = false;
        set_state_locked(MUSE_PAM_OTA_ERROR, -1, "", "Disallowed update URL");
        portEXIT_CRITICAL(&s_lock);
        return false;
    }

    ESP_LOGI(TAG, "starting pinned OTA install: %s (%u bytes)", m.version, (unsigned)m.size);
    ota_start_pinned(m.url, m.sha256, m.size, on_ota_status, on_ota_progress, NULL);
    return true;
}

#endif /* CONFIG_MUSE_PAM_OTA */
