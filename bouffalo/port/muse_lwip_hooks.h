/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

/* Preserve the SDK's Ethernet hook when adding the Home Link IP hook. */
#include "lwiphooks.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/ip4.h"

static inline int muse_lwip_ip4_input(struct pbuf *p, struct netif *input)
{
    const struct netif *netif;
    const struct ip_hdr *header = p->payload;
    const uint16_t first_length = p->len;

    if (input->napt || first_length < IP_HLEN || IPH_V(header) != 4) {
        return 0;
    }

    NETIF_FOREACH(netif)
    {
        if (netif->napt) {
            break;
        }
    }
    if (!netif) {
        return 0;
    }

    ip4_addr_t destination;
    ip4_addr_copy(destination, header->dest);
    const ip4_addr_t *input_address = netif_ip4_addr(input);
    if (!ip4_addr_cmp(&destination, input_address)) {
        /* Return traffic is addressed to the Wi-Fi interface before NAPT. */
        NETIF_FOREACH(netif)
        {
            if (netif->napt &&
                ip4_addr_netcmp(&destination, netif_ip4_addr(netif), netif_ip4_netmask(netif))) {
                pbuf_free(p);
                return 1;
            }
        }
        return 0;
    }

    /* NAPT inspects transport headers before lwIP validates them. It cannot
     * read across pbufs or interpret an IPv4 fragment as a transport packet. */
    uint16_t transport_length;
    switch (IPH_PROTO(header)) {
    case IP_PROTO_TCP:
        transport_length = 20;
        break;
    case IP_PROTO_UDP:
    case IP_PROTO_ICMP:
        transport_length = 8;
        break;
    default:
        return 0;
    }
    const uint16_t header_length = IPH_HL_BYTES(header);
    const uint16_t required = header_length + transport_length;
    const uint16_t fragment = lwip_ntohs(IPH_OFFSET(header));
    if (header_length < IP_HLEN || required > first_length ||
        required > lwip_ntohs(IPH_LEN(header)) || (fragment & (IP_OFFMASK | IP_MF)) != 0) {
        pbuf_free(p);
        return 1;
    }
    return 0;
}

#define LWIP_HOOK_IP4_INPUT(p, input) muse_lwip_ip4_input((p), (input))
