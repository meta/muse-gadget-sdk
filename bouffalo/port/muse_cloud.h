#pragma once
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>
void muse_cloud_init(void);
bool muse_cloud_saved_wifi(char ssid[33],char password[64]);
int muse_cloud_provision(cJSON *root);
/* Local UART recovery: verify and replace only Wi-Fi, keeping account tokens. */
int muse_cloud_update_wifi(const char *ssid,const char *password);
int muse_cloud_unpair(void);
/* Nonblocking: safe from the Noise receive task while provisioning owns the gate. */
void muse_cloud_revoke(void);
void muse_ble_pairing_status(const char *status,uint32_t generation);
void muse_ble_setup_complete(void);
void muse_ble_setup_clear(void);
