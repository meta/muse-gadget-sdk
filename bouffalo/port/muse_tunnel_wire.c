/* SPDX-License-Identifier: Apache-2.0 */
#include "muse_tunnel_wire.h"
bool muse_tunnel_decode(const uint8_t *data, size_t length, muse_packet_fn deliver, void *ctx)
{
    if (!data || !length)
        return false;
    if (length == 1)
        return data[0] == 0;
    size_t offset = 0;
    while (offset < length) {
        if (length - offset < 2)
            return false;
        size_t n = data[offset] | ((size_t)data[offset + 1] << 8);
        offset += 2;
        if (n < 20 || n > MUSE_TUNNEL_MTU || n > length - offset)
            return false;
        const uint8_t *ip = data + offset;
        if ((ip[0] >> 4) != 4 || (ip[0] & 15) < 5 || (size_t)(ip[0] & 15) * 4 > n ||
            (((size_t)ip[2] << 8) | ip[3]) != n)
            return false;
        /* The SDK's forwarding NAPT reads transport headers before any local
         * TCP/UDP validation. Only forward bounded, unfragmented headers.
         * DF is allowed; reserved/MF/fragment-offset bits are not. */
        if ((ip[6] & 0xbf) || ip[7])
            return false;
        size_t ihl = (ip[0] & 15) * 4, transport = n - ihl;
        if (ip[9] == 6) {
            if (transport < 20 || (ip[ihl + 12] >> 4) < 5 ||
                (size_t)(ip[ihl + 12] >> 4) * 4 > transport)
                return false;
        } else if (ip[9] == 17) {
            if (transport < 8 || (((size_t)ip[ihl + 4] << 8) | ip[ihl + 5]) != transport)
                return false;
        } else if (ip[9] == 1) {
            if (transport < 8)
                return false;
        } else
            return false;
        offset += n;
    }
    for (offset = 0; offset < length;) {
        size_t n = data[offset] | ((size_t)data[offset + 1] << 8);
        offset += 2;
        if (deliver)
            deliver(data + offset, n, ctx);
        offset += n;
    }
    return true;
}
