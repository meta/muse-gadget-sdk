#pragma once
#include "muse_http.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include "FreeRTOS.h"
#include "semphr.h"
#include "muse_json.h"
#define CONFIG_HOMEHUB_PAIRING_AUTH_EPOCH 0
#define ESP_LOGI(tag, fmt, ...) printf("[I] %s: " fmt "\r\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) printf("[W] %s: " fmt "\r\n", tag, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) printf("[E] %s: " fmt "\r\n", tag, ##__VA_ARGS__)
#ifdef __cplusplus
extern "C" {
#endif
void esp_fill_random(void *out, size_t len);
int64_t esp_timer_get_time(void);
extern volatile bool muse_wifi_ready;
extern volatile bool muse_wifi_manager_ready;
extern char muse_device_name[32];
extern char muse_mac[18];
extern char muse_node_id[48];
extern char muse_device_id[48];
void muse_clock_init(void);
int muse_clock_set(uint64_t epoch_seconds);
bool muse_clock_ready(void);
void muse_clock_sync_start(void);
extern volatile bool muse_noise_connected;
extern volatile bool muse_noise_active;
#if defined(CONFIG_MUSE_MEDIA) || defined(CONFIG_MUSE_HOME_LINK)
/* Commands that reply later post their link.result through the session task. */
bool muse_noise_session_current(uint32_t generation);
void muse_noise_queue_result(uint32_t generation, const char *request_id, cJSON *result);
#endif
int muse_noise_selftest(void);
void muse_ble_start(void);
void muse_ble_wifi_scan_done(void);
void muse_pairing_confirm(void);
bool muse_pairing_confirm_generation(uint32_t generation);
int muse_wifi_connect(const char *ssid, const char *password);
void muse_ble_dispatch(const char *json, int decrypted);
int muse_noise_start(const char *host, unsigned port, const char *vm_id, const char *token, int tls);
void muse_noise_stop(void);
#ifdef __cplusplus
}
#endif
