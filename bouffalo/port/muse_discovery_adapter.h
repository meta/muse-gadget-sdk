/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "muse_platform.h"
#include "task.h"
#include "cJSON.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#include "lwip/ip4_addr.h"
#include "mm.h"
#include <stdlib.h>
#include <string.h>
typedef struct netif esp_netif_t;
typedef struct {
    ip4_addr_t ip, netmask, gw;
} esp_netif_ip_info_t;
#define ESP_OK 0
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(p) ip4_addr1(p), ip4_addr2(p), ip4_addr3(p), ip4_addr4(p)
static inline esp_netif_t *wifi_mgr_get_netif(void)
{
    return netif_default;
}
static inline bool wifi_mgr_is_connected(void)
{
    return muse_wifi_ready;
}
static inline struct netif *esp_netif_get_netif_impl(esp_netif_t *n)
{
    return n;
}
static inline int esp_netif_get_ip_info(esp_netif_t *n, esp_netif_ip_info_t *out)
{
    if (!n || !out)
        return -1;
    LOCK_TCPIP_CORE();
    out->ip = *netif_ip4_addr(n);
    out->netmask = *netif_ip4_netmask(n);
    out->gw = *netif_ip4_gw(n);
    UNLOCK_TCPIP_CORE();
    return ESP_OK;
}
/* Discovery buffers stay out of the internal heap the Wi-Fi driver depends on. */
static inline void *discovery_malloc(size_t size)
{
    return kmalloc(size, MM_FLAG_HEAP_PSRAM_0);
}
static inline void *discovery_calloc(size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size)
        return NULL;
    void *p = discovery_malloc(n * size);
    if (p)
        memset(p, 0, n * size);
    return p;
}
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define heap_caps_malloc(size, caps) discovery_malloc(size)
#define heap_caps_calloc(n, size, caps) discovery_calloc(n, size)
/* Only the generated upstream discovery translation unit includes this shim. */
#define malloc discovery_malloc
#define calloc discovery_calloc
