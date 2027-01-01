/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// The Pocket-Dongle-S3's status screen, drawn into a 160x80 RGB565 frame:
// plain C with no hardware, so the host tests draw it too
// (tests/test_pocket_dongle_status.py).

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "led_status.h"

#define DONGLE_W 160
#define DONGLE_H 80
#define DONGLE_FRAME_BYTES (DONGLE_W * DONGLE_H * 2)
// One column of the traffic graph per second.
#define DONGLE_HISTORY DONGLE_W

typedef enum {
    DONGLE_PAGE_HOME,      // the agent's name, the connection, Wi-Fi and address
    DONGLE_PAGE_TRAFFIC,   // the home-network tunnel
    DONGLE_PAGE_DEVICE,    // uptime, memory and totals
    DONGLE_PAGES,
} dongle_page_t;

// Everything a page shows. Zero it before filling it in: the screen is drawn
// again only when its bytes change.
typedef struct {
    uint8_t page;             // dongle_page_t
    uint8_t state;            // led_state_t
    bool no_token;            // no SDK token, which pairing needs
    bool online;              // on Wi-Fi, with an address
    int8_t rssi;              // dBm, 0 for unknown
    uint8_t ip[4];
    uint8_t memory_pct;       // internal RAM in use
    char title[48];           // the agent's name, "" before it's known
    char ssid[33];
    uint32_t uptime_min;
    uint32_t online_min;      // since this Wi-Fi connection got its address
    uint64_t from_bytes;      // through the tunnel since boot
    uint64_t to_bytes;
    uint32_t from_kbps[DONGLE_HISTORY];   // oldest first
    uint32_t to_kbps[DONGLE_HISTORY];
} dongle_view_t;

// Frames hold each pixel high byte first, as the panel and Muse's images do.
void dongle_draw_page(uint8_t *frame, const dongle_view_t *view);
// A prompt fills the screen: Link's setup prompt, or an update's.
void dongle_draw_prompt(uint8_t *frame, bool update);
