/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "wake_on_lan.h"

#include <assert.h>
#include <string.h>

int main(void) {
    static const uint8_t address[] = {0x02, 0xa1, 0xb2, 0xc3, 0xd4, 0xe5};
    uint8_t packet[WAKE_ON_LAN_PACKET_SIZE];
    assert(sizeof(packet) == 102);
    assert(wake_on_lan_make_packet("02:a1:B2:c3:D4:e5", packet));
    for (unsigned i = 0; i < 6; ++i) assert(packet[i] == 0xff);
    for (unsigned i = 0; i < 16; ++i) {
        assert(memcmp(packet + 6 + i * sizeof(address), address, sizeof(address)) == 0);
    }

    uint8_t hyphen_packet[WAKE_ON_LAN_PACKET_SIZE];
    assert(wake_on_lan_make_packet("02-A1-B2-C3-D4-E5", hyphen_packet));
    assert(memcmp(packet, hyphen_packet, sizeof(packet)) == 0);
    assert(wake_on_lan_make_packet("00:00:00:00:00:01", hyphen_packet));

    static const char *const invalid[] = {
        NULL, "", "02:a1:b2:c3:d4", "02:a1:b2:c3:d4:e5:ff", " 02:a1:b2:c3:d4:e5",
        "02:a1:b2:c3:d4:e5\n", "02:a1-b2:c3:d4:e5", "02.a1.b2.c3.d4.e5",
        "02:a1:b2:c3:d4:eg", "02a1b2c3d4e5", "00:00:00:00:00:00",
        "ff:ff:ff:ff:ff:ff", "01:00:5e:00:00:01", "33:33:00:00:00:01",
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(!wake_on_lan_make_packet(invalid[i], packet));
    }
    return 0;
}
