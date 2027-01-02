/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { WAKE_ON_LAN_PACKET_SIZE = 102 };

bool wake_on_lan_make_packet(const char *mac, uint8_t packet[WAKE_ON_LAN_PACKET_SIZE]);

typedef enum {
    WAKE_ON_LAN_SENT,
    WAKE_ON_LAN_NOT_CONNECTED,
    WAKE_ON_LAN_SEND_FAILED,
} wake_on_lan_status_t;

wake_on_lan_status_t wake_on_lan_send(const uint8_t packet[WAKE_ON_LAN_PACKET_SIZE],
                                     unsigned *sent);
