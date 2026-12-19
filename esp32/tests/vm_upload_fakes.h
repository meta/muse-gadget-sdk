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

/* The bits of ESP-IDF, FreeRTOS and muse_link.h that components/muse/muse_vm_upload.c uses, for
 * test_vm_upload.py: one task. Every header it includes is this one; the calls go to
 * vm_upload_harness.c. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define CONFIG_HOMEHUB_BLE_NAME_PREFIX "MuseGadget"
#define CONFIG_HOMEHUB_BLE_NAME_SUFFIX ""

typedef int esp_err_t;
#define ESP_LOGI(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)
#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)

#define ESP_MAC_WIFI_STA 0
esp_err_t esp_read_mac(uint8_t *mac, int type);
uint32_t esp_random(void);
int64_t esp_timer_get_time(void);

typedef int BaseType_t;
typedef void *SemaphoreHandle_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
#define portMAX_DELAY 0xffffffffu
#define taskENTER_CRITICAL(m) ((void)(m))
#define taskEXIT_CRITICAL(m) ((void)(m))
/* Held or not: one task, so a held one is never given back while a take waits. */
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { static int m[2], n; return &m[n++ & 1]; }
static inline void vSemaphoreDelete(SemaphoreHandle_t s) { (void)s; }
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, uint32_t ticks)
{
    (void)ticks;
    if (*(int *)s) return 0;
    *(int *)s = 1;
    return pdTRUE;
}
static inline BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { *(int *)s = 0; return pdTRUE; }
void vTaskDelay(uint32_t ticks);

/* muse_link.h's requests on Link's session */
typedef void (*muse_link_req_cb)(void *ctx, int status, const uint8_t *data, size_t len, bool end);
int64_t muse_link_req_open(const char *verb, const char *path, const char *const *headers, bool end_body,
                           muse_link_req_cb cb, void *ctx);
bool muse_link_req_send(int64_t id, const void *data, size_t len, bool end_body, int wait_ms);
void muse_link_req_cancel(int64_t id);
