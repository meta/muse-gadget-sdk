/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define CONFIG_MUSE_HOME_LINK 1
#include "muse_home_link.h"
#include "muse_tunnel_wire.h"
#define pdTRUE 1
#define LOCK_TCPIP_CORE() ((void)0)
#define UNLOCK_TCPIP_CORE() ((void)0)
typedef struct {
    uint16_t length;
    uint8_t bytes[MUSE_TUNNEL_MTU + 2];
} packet_t;
static packet_t transmit;
static int queue, tunnel;
static unsigned queued;
static bool muse_wifi_ready, added, opening, needs_reset, start_ok;
static volatile bool connected;
static int64_t now_us, attempted, last_rx, last_ping;
static uint32_t rx_packets, tx_packets, invalid_batches, opens, drops;
static int64_t esp_timer_get_time(void)
{
    return now_us;
}
static int xQueueReceive(int q, packet_t *p, int wait)
{
    (void)q;
    (void)wait;
    if (!queued)
        return 0;
    queued--;
    p->length = 3;
    p->bytes[0] = 1;
    p->bytes[1] = 0;
    p->bytes[2] = 0x45;
    return pdTRUE;
}
static void netif_set_link_up(int *n)
{
    (void)n;
}
static bool start(void)
{
    added = start_ok;
    return start_ok;
}
static void stop_tunnel(void)
{
    connected = opening = added = false;
    queued = 0;
}
static void deliver(const uint8_t *data, size_t n, void *ctx)
{
    (void)data;
    (void)n;
    (void)ctx;
    rx_packets++;
}
bool muse_tunnel_decode(const uint8_t *data, size_t n, muse_packet_fn cb, void *ctx)
{
    if (n < 2)
        return false;
    cb(data, n, ctx);
    return true;
}
#include "home_link_impl.h" /* extracted from port/muse_home_link.c */
/* Session side: records every stream 2 write and whether the session survived. */
static muse_tunnel_op_t ops[256];
static unsigned op_count;
static bool emit_ok, session_alive;
static bool emit(void *ctx, muse_tunnel_op_t op, const uint8_t *data, size_t n)
{
    (void)ctx;
    (void)data;
    (void)n;
    assert(op_count < 256);
    ops[op_count++] = op;
    return emit_ok;
}
static void run(unsigned ms)
{
    for (unsigned t = 0; t < ms; t += 100) {
        now_us += 100000;
        if (!muse_home_link_tick(emit, NULL))
            session_alive = false;
    }
}
static unsigned count(muse_tunnel_op_t op)
{
    unsigned n = 0;
    for (unsigned i = 0; i < op_count; i++)
        n += ops[i] == op;
    return n;
}
static muse_tunnel_op_t last(unsigned back)
{
    assert(op_count > back);
    return ops[op_count - 1 - back];
}
static void reset(void)
{
    now_us = 1000000;
    attempted = last_rx = last_ping = 0;
    queued = 0;
    connected = opening = added = needs_reset = false;
    muse_wifi_ready = start_ok = emit_ok = session_alive = true;
    op_count = opens = drops = 0;
}
static void connect_tunnel(void)
{
    run(100);
    assert(opening && last(0) == MUSE_TUNNEL_OPEN);
    muse_home_link_response(200, false);
    assert(connected && !opening);
    op_count = 0;
}
int main(void)
{
    /* Refused open: tunnel down, session kept, plain reopen after 5 s. */
    reset();
    run(100);
    assert(last(0) == MUSE_TUNNEL_OPEN);
    muse_home_link_response(403, true);
    assert(!connected && !opening && !needs_reset);
    op_count = 0;
    run(4800);
    assert(op_count == 0);
    run(300);
    assert(op_count == 1 && last(0) == MUSE_TUNNEL_OPEN && session_alive);
    /* Refused with the stream left open: the server still holds the id. */
    reset();
    run(100);
    muse_home_link_response(403, false);
    assert(!connected && needs_reset);
    op_count = 0;
    run(5000);
    assert(op_count == 2 && last(1) == MUSE_TUNNEL_RESET && last(0) == MUSE_TUNNEL_OPEN &&
           session_alive);
    muse_home_link_response(200, false);
    assert(connected);
    /* A response that no open is waiting for is ignored. */
    muse_home_link_response(200, false);
    assert(connected);
    muse_home_link_server_reset();
    assert(!connected);
    muse_home_link_response(200, false);
    assert(!connected);
    /* No response: give up after 30 s, reset stream 2, open again. */
    reset();
    run(100);
    op_count = 0;
    run(29900);
    assert(op_count == 0 && opening);
    run(100);
    assert(op_count == 2 && last(1) == MUSE_TUNNEL_RESET && last(0) == MUSE_TUNNEL_OPEN &&
           session_alive);
    muse_home_link_response(200, false);
    assert(connected);
    /* Nothing received for 65 s: keepalives first, then reset and reopen. */
    reset();
    connect_tunnel();
    run(64900);
    assert(connected && count(MUSE_TUNNEL_BODY) == 3);
    op_count = 0;
    run(200);
    assert(!connected && opening && op_count == 2);
    assert(last(1) == MUSE_TUNNEL_RESET && last(0) == MUSE_TUNNEL_OPEN && drops == 1 &&
           session_alive);
    /* Server reset: it already dropped the stream, so no reset from us. */
    reset();
    connect_tunnel();
    muse_home_link_server_reset();
    assert(!connected && !needs_reset);
    run(5000);
    assert(op_count == 1 && last(0) == MUSE_TUNNEL_OPEN && session_alive);
    /* Server ended its half: deliver the data, then reset before reopening. */
    reset();
    connect_tunnel();
    uint8_t batch[3] = {1, 0, 0x45};
    muse_home_link_receive(batch, sizeof(batch), true);
    assert(rx_packets && !connected && needs_reset);
    run(5000);
    assert(op_count == 2 && last(1) == MUSE_TUNNEL_RESET && last(0) == MUSE_TUNNEL_OPEN &&
           session_alive);
    /* An empty closing chunk is not an invalid batch. */
    reset();
    connect_tunnel();
    invalid_batches = 0;
    muse_home_link_receive(batch, 0, true);
    assert(!connected && needs_reset && !invalid_batches);
    /* Accepted but the local netif could not start. */
    reset();
    run(100);
    start_ok = false;
    muse_home_link_response(200, false);
    assert(!connected && needs_reset);
    start_ok = true;
    op_count = 0;
    run(5000);
    assert(op_count == 2 && last(1) == MUSE_TUNNEL_RESET && session_alive);
    /* A new Noise session starts with fresh stream ids: no stale reset. */
    reset();
    connect_tunnel();
    muse_home_link_receive(batch, sizeof(batch), true);
    assert(needs_reset);
    muse_home_link_down();
    assert(!needs_reset);
    run(5000);
    assert(op_count == 1 && last(0) == MUSE_TUNNEL_OPEN);
    /* Wi-Fi loss only takes the tunnel down. */
    reset();
    connect_tunnel();
    muse_wifi_ready = false;
    run(100);
    assert(!connected && session_alive);
    /* Packets flow while connected. */
    reset();
    connect_tunnel();
    queued = 2;
    run(100);
    assert(count(MUSE_TUNNEL_BODY) == 2 && tx_packets == 2);
    /* Only a failed write ends the session. */
    reset();
    emit_ok = false;
    run(100);
    assert(!session_alive);
    reset();
    connect_tunnel();
    emit_ok = false;
    queued = 1;
    run(100);
    assert(!session_alive);
    puts("HOME_LINK_FAILURE_PASS: refused, timed-out, reset and ended tunnels keep the session (13 "
         "cases)");
    return 0;
}
