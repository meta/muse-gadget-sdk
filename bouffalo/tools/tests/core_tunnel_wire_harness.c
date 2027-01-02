/* SPDX-License-Identifier: Apache-2.0 */
#include "muse_tunnel_wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned packets;
static void receive(const uint8_t *p, size_t n, void *ctx)
{
    (void)ctx;
    assert(n >= 28 && n <= MUSE_TUNNEL_MTU);
    assert((p[0] >> 4) == 4);
    packets++;
}
static size_t make(uint8_t *batch, size_t n, unsigned protocol)
{
    memset(batch, 0, n + 2);
    batch[0] = n;
    batch[1] = n >> 8;
    uint8_t *ip = batch + 2;
    ip[0] = 0x45;
    ip[2] = n >> 8;
    ip[3] = n;
    ip[9] = protocol;
    if (protocol == 6 && n >= 40)
        ip[32] = 0x50;
    if (protocol == 17 && n >= 28) {
        ip[24] = (n - 20) >> 8;
        ip[25] = n - 20;
    }
    return n + 2;
}
int main(void)
{
    uint8_t batch[2600];
    size_t n = make(batch, 28, 1);
    assert(muse_tunnel_decode(batch, n, receive, NULL) && packets == 1);
    memcpy(batch + n, batch, n);
    packets = 0;
    assert(muse_tunnel_decode(batch, n * 2, receive, NULL) && packets == 2);
    batch[n * 2 - 1] = 1; /* ICMP payload bytes are opaque. */
    packets = 0;
    assert(muse_tunnel_decode(batch, n * 2, receive, NULL) && packets == 2);
    batch[n] = 29;
    packets = 0;
    assert(!muse_tunnel_decode(batch, n * 2, receive, NULL) && packets == 0);
    batch[n] = 28;
    batch[n + 2] = 0x65;
    assert(!muse_tunnel_decode(batch, n * 2, receive, NULL) && packets == 0);
    batch[n + 2] = 0x44;
    assert(!muse_tunnel_decode(batch, n * 2, receive, NULL));
    batch[n + 2] = 0x4f;
    assert(!muse_tunnel_decode(batch, n * 2, receive, NULL));
    batch[n + 2] = 0x45;
    batch[n + 5] = 27;
    assert(!muse_tunnel_decode(batch, n * 2, receive, NULL));
    batch[n + 5] = 28;
    assert(!muse_tunnel_decode(batch, n * 2 - 1, receive, NULL));
    uint8_t pong = 0;
    assert(muse_tunnel_decode(&pong, 1, receive, NULL));
    pong = 1;
    assert(!muse_tunnel_decode(&pong, 1, receive, NULL));
    assert(!muse_tunnel_decode(NULL, 0, receive, NULL));
    n = make(batch, MUSE_TUNNEL_MTU, 17);
    assert(muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, MUSE_TUNNEL_MTU + 1, 17);
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    /* NAPT reads transport headers before the local UDP/TCP stack validates
     * them. Reject short headers and fragmented traffic at this edge. */
    n = make(batch, 40, 6);
    assert(muse_tunnel_decode(batch, n, receive, NULL));
    batch[34] = 0x40;
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    batch[34] = 0x60;
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, 39, 6);
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, 27, 1);
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, 27, 17);
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, 28, 17);
    batch[27] = 7;
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, 28, 17);
    batch[27] = 9;
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, 28, 47);
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    n = make(batch, 28, 1);
    batch[8] = 0x40;
    assert(muse_tunnel_decode(batch, n, receive, NULL));
    batch[8] = 0x20;
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    batch[8] = 0x80;
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    batch[8] = 0;
    batch[9] = 1;
    assert(!muse_tunnel_decode(batch, n, receive, NULL));
    /* Deterministic malformed-data exercise under ASan/UBSan. */
    uint32_t seed = 0x31415926;
    for (unsigned round = 0; round < 20000; round++) {
        seed = 1664525 * seed + 1013904223;
        size_t n = seed % sizeof(batch);
        for (size_t i = 0; i < n; i++) {
            seed = 1664525 * seed + 1013904223;
            batch[i] = seed >> 24;
        }
        muse_tunnel_decode(batch, n, receive, NULL);
    }
    puts("TUNNEL_WIRE_PASS: IPv4 batches, MTU, transport bounds, fragments, pong, all-or-nothing, "
         "20000 fuzz inputs");
}
