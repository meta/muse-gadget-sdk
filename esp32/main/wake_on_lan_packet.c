/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "wake_on_lan.h"

#include <string.h>

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool wake_on_lan_make_packet(const char *mac, uint8_t packet[WAKE_ON_LAN_PACKET_SIZE]) {
    uint8_t address[6];
    if (!mac || strlen(mac) != 17 || (mac[2] != ':' && mac[2] != '-')) return false;
    const char separator = mac[2];
    uint8_t any = 0;
    for (unsigned i = 0; i < sizeof(address); ++i) {
        const unsigned pos = i * 3;
        const int high = hex_digit(mac[pos]);
        const int low = hex_digit(mac[pos + 1]);
        if (high < 0 || low < 0 || (i < 5 && mac[pos + 2] != separator)) return false;
        address[i] = (uint8_t)((high << 4) | low);
        any |= address[i];
    }
    // The group bit rejects both multicast and the all-ones broadcast address.
    if (!any || (address[0] & 1)) return false;

    memset(packet, 0xff, 6);
    for (unsigned i = 0; i < 16; ++i) {
        memcpy(packet + 6 + i * sizeof(address), address, sizeof(address));
    }
    return true;
}
