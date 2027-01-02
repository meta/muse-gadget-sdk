/* SPDX-License-Identifier: Apache-2.0
 * Bouffalo adapter for the public Muse Gadget API tunnel (/api/gadget/tunnel).
 * Protocol reference: Meta esp32/main/{noise_tunnel.cpp,tunnel_netif.c}.
 * All Noise writes stay on the session task; lwIP callbacks never block on TLS.
 */
#include "muse_home_link.h"
#include "muse_tunnel_wire.h"
#include "muse_platform.h"
#include "queue.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#include "lwip/pbuf.h"
#include "lwip/mem.h"
#include "lwip/lwip_napt.h"
#include "task.h"
#include <string.h>
#define LINK_PSRAM __attribute__((section(".psram_noinit"), aligned(64)))
#define SLOTS 16
typedef struct {
    uint16_t length;
    uint8_t bytes[MUSE_TUNNEL_MTU + 2];
} packet_t;
static uint8_t queue_storage[SLOTS * sizeof(packet_t)] LINK_PSRAM;
static packet_t transmit LINK_PSRAM; /* session-owner scratch */
static StaticQueue_t queue_tcb;
static QueueHandle_t queue;
static struct netif tunnel;
static bool added, opening;
/* The server may still track stream 2 after a local give-up; reset it before reuse. */
static bool needs_reset;
static volatile bool connected;
static int64_t attempted, last_rx, last_ping;
static uint32_t rx_packets, tx_packets, dropped, invalid_batches, opens, drops;
static err_t output(struct netif *n, struct pbuf *p, const ip4_addr_t *ip)
{
    (void)n;
    (void)ip;
    if (!connected || !queue || p->tot_len > MUSE_TUNNEL_MTU)
        return ERR_IF;
    /* lwIP calls under its core lock. Scratch is distinct from the TX consumer. */
    static packet_t item LINK_PSRAM;
    item.length = p->tot_len + 2;
    item.bytes[0] = p->tot_len & 255;
    item.bytes[1] = p->tot_len >> 8;
    if (pbuf_copy_partial(p, item.bytes + 2, p->tot_len, 0) != p->tot_len)
        return ERR_BUF;
    if (xQueueSend(queue, &item, 0) != pdTRUE) {
        dropped++;
        return ERR_MEM;
    }
    return ERR_OK;
}
static err_t initialize(struct netif *n)
{
    n->name[0] = 'm';
    n->name[1] = 't';
    n->mtu = MUSE_TUNNEL_MTU;
    n->output = output;
    n->flags = 0;
    return ERR_OK;
}
static bool start(void)
{
    if (added)
        return true;
    if (!queue)
        queue = xQueueCreateStatic(SLOTS, sizeof(packet_t), queue_storage, &queue_tcb);
    if (!queue)
        return false;
    ip4_addr_t ip, mask, gw;
    ip4addr_aton("10.42.0.1", &ip);
    ip4addr_aton("255.255.255.0", &mask);
    ip4addr_aton("10.42.0.2", &gw);
    LOCK_TCPIP_CORE();
    /* The fixed SDK tunnel subnet must not shadow an existing LAN route. */
    if (!netif_default || ip4_addr_netcmp(netif_ip4_addr(netif_default), &ip, &mask)) {
        UNLOCK_TCPIP_CORE();
        printf("MUSE TUNNEL_START_FAILED network_or_subnet\r\n");
        return false;
    }
    /* SDK NAPT uses an assert on allocation failure. Reserve-check under the
     * same lock before its bounded 32-entry allocation (no concurrent lwIP alloc). */
    void *probe = mem_malloc(4096);
    if (!probe) {
        UNLOCK_TCPIP_CORE();
        printf("MUSE TUNNEL_START_FAILED lwip_memory\r\n");
        return false;
    }
    mem_free(probe);
    struct netif *n = netif_add(&tunnel, &ip, &mask, &gw, NULL, initialize, tcpip_input);
    if (n) {
        netif_set_up(n);
        ip_napt_enable_no(n->num, 1);
        added = true;
    }
    UNLOCK_TCPIP_CORE();
    return added;
}
static void stop_tunnel(void)
{
    LOCK_TCPIP_CORE();
    connected = false;
    opening = false;
    if (added) {
        netif_set_link_down(&tunnel);
        ip_napt_enable_no(tunnel.num, 0);
        netif_remove(&tunnel);
        added = false;
    }
    if (queue)
        xQueueReset(queue);
    UNLOCK_TCPIP_CORE();
}
void muse_home_link_down(void)
{
    stop_tunnel();
    needs_reset = false;
}
/* Drop only the tunnel; the link-control session and its commands stay up. */
static void tunnel_lost(const char *why, bool reset)
{
    printf("MUSE TUNNEL_DOWN reason=%s\r\n", why);
    stop_tunnel();
    needs_reset = reset;
    drops++;
}
static void deliver(const uint8_t *data, size_t n, void *ctx)
{
    (void)ctx;
    /* Forwarding needs room for the Wi-Fi/Ethernet link header. This SDK has
     * PBUF_POOL_SIZE=0, so use its internal RAM heap rather than PBUF_POOL. */
    struct pbuf *p = pbuf_alloc(PBUF_LINK, n, PBUF_RAM);
    if (!p) {
        dropped++;
        return;
    }
    if (pbuf_take(p, data, n) != ERR_OK || tunnel.input(p, &tunnel) != ERR_OK) {
        pbuf_free(p);
        dropped++;
    } else
        rx_packets++;
}
void muse_home_link_receive(const uint8_t *data, size_t n, bool ended)
{
    if (!connected)
        return;
    /* Serialize with netif teardown and the TCP/IP core. tcpip_input handles
     * the SDK's recursive core lock; packets are copied before returning. */
    if (n) {
        LOCK_TCPIP_CORE();
        bool valid = muse_tunnel_decode(data, n, deliver, NULL);
        if (valid)
            last_rx = esp_timer_get_time();
        else
            invalid_batches++;
        UNLOCK_TCPIP_CORE();
    }
    /* Only the server's half closed; reset our half before reusing the id. */
    if (ended)
        tunnel_lost("server_end", true);
}
void muse_home_link_response(unsigned status, bool ended)
{
    if (!opening) {
        printf("MUSE TUNNEL_RESPONSE_IGNORED status=%u\r\n", status);
        return;
    }
    if (status < 200 || status >= 300 || ended) {
        printf("MUSE TUNNEL_REJECTED status=%u end=%u\r\n", status, ended);
        /* A refusal that leaves the stream open still holds the id on the server. */
        tunnel_lost("rejected", !ended);
        return;
    }
    if (!start()) {
        tunnel_lost("netif", true);
        return;
    }
    LOCK_TCPIP_CORE();
    connected = true;
    opening = false;
    netif_set_link_up(&tunnel);
    UNLOCK_TCPIP_CORE();
    last_rx = last_ping = esp_timer_get_time();
    opens++;
    printf("MUSE TUNNEL_CONNECTED\r\n");
}
void muse_home_link_server_reset(void)
{
    if (connected || opening)
        tunnel_lost("server_reset", false);
}
bool muse_home_link_tick(muse_tunnel_emit_fn emit, void *ctx)
{
    int64_t now = esp_timer_get_time();
    if (!muse_wifi_ready) {
        muse_home_link_down();
        return true;
    }
    if (opening && now - attempted >= 30000000)
        tunnel_lost("open_timeout", true);
    else if (connected && now - last_rx >= 65000000)
        tunnel_lost("keepalive_timeout", true);
    if (!connected && !opening) {
        if (attempted && now - attempted < 5000000)
            return true;
        attempted = now;
        if (needs_reset) {
            if (!emit(ctx, MUSE_TUNNEL_RESET, NULL, 0))
                return false;
            needs_reset = false;
        }
        opening = true;
        return emit(ctx, MUSE_TUNNEL_OPEN, NULL, 0);
    }
    if (!connected)
        return true;
    for (unsigned i = 0; i < 4 && xQueueReceive(queue, &transmit, 0) == pdTRUE; i++) {
        if (!emit(ctx, MUSE_TUNNEL_BODY, transmit.bytes, transmit.length))
            return false;
        tx_packets++;
    }
    if (now - last_ping >= 20000000) {
        uint8_t ping = 0;
        last_ping = now;
        if (!emit(ctx, MUSE_TUNNEL_BODY, &ping, 1))
            return false;
    }
    return true;
}
bool muse_home_link_connected(void)
{
    return connected;
}
cJSON *muse_home_link_status(void)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "connected", connected);
    cJSON_AddBoolToObject(r, "opening", opening);
    cJSON_AddNumberToObject(r, "rx_packets", rx_packets);
    cJSON_AddNumberToObject(r, "tx_packets", tx_packets);
    cJSON_AddNumberToObject(r, "dropped", dropped);
    cJSON_AddNumberToObject(r, "invalid_batches", invalid_batches);
    cJSON_AddNumberToObject(r, "opens", opens);
    cJSON_AddNumberToObject(r, "drops", drops);
    return r;
}
