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

#include "view.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "pixel_font.h"

#define BLACK 0x0000
#define WHITE 0xffff
#define GRAY  0x9cd3
#define DIM   0x2945
#define GREEN 0x07e0
#define AMBER 0xfd20
#define RED   0xf9e7
#define BLUE  0x3c9f
#define NAVY  0x0013

// ---- Drawing -------------------------------------------------------------------

static void fill(uint8_t *frame, int x, int y, int w, int h, uint16_t color) {
    for (int row = y < 0 ? 0 : y; row < y + h && row < DONGLE_H; row++) {
        for (int col = x < 0 ? 0 : x; col < x + w && col < DONGLE_W; col++) {
            uint8_t *px = frame + 2 * (row * DONGLE_W + col);
            px[0] = (uint8_t)(color >> 8);
            px[1] = (uint8_t)color;
        }
    }
}

// The next character of UTF-8 text, as one this font has: '?' stands in for
// any other, once for all its bytes.
static char next_char(const char **text) {
    unsigned char c = (unsigned char)*(*text)++;
    if (c >= PIXEL_FONT_FIRST && c <= PIXEL_FONT_LAST) return (char)c;
    while (((unsigned char)**text & 0xc0) == 0x80) (*text)++;
    return '?';
}

// A glyph's own columns, without the blank ones beside it, so an IPv4 address
// fits across the screen at twice the size.
static const uint8_t *glyph(char c, int *width) {
    const uint8_t *columns = pixel_font[c - PIXEL_FONT_FIRST];
    int from = 0, to = PIXEL_FONT_WIDTH;
    while (from < to && !columns[from]) from++;
    while (to > from && !columns[to - 1]) to--;
    *width = to > from ? to - from : 2;   // a space
    return to > from ? columns + from : columns;
}

static int text_width(const char *text, int scale) {
    int total = 0;
    while (*text) {
        int w;
        glyph(next_char(&text), &w);
        total += (w + 1) * scale;
    }
    return total ? total - scale : 0;
}

// Draws text from x, and ends with ".." if it would pass `right`.
static void draw_text(uint8_t *frame, int x, int y, int right, int scale, uint16_t color, const char *text) {
    bool cut = x + text_width(text, scale) > right;
    int limit = cut ? right - text_width("..", scale) - scale : right;
    while (*text) {
        int w;
        const uint8_t *columns = glyph(next_char(&text), &w);
        if (x + w * scale > limit) break;
        for (int i = 0; i < w; i++) {
            for (int bit = 0; bit < PIXEL_FONT_HEIGHT; bit++) {
                if (columns[i] >> bit & 1) fill(frame, x + i * scale, y + bit * scale, scale, scale, color);
            }
        }
        x += (w + 1) * scale;
    }
    if (cut) draw_text(frame, x, y, DONGLE_W + 2 * scale, scale, color, "..");
}

static void draw_right(uint8_t *frame, int y, uint16_t color, const char *text) {
    draw_text(frame, DONGLE_W - text_width(text, 1), y, DONGLE_W, 1, color, text);
}

// A line for each half of `text`, parted at '\n'.
static void draw_big(uint8_t *frame, int y, uint16_t color, const char *text) {
    char line[24];
    const char *second = strchr(text, '\n');
    snprintf(line, sizeof(line), "%.*s", second ? (int)(second - text) : (int)strlen(text), text);
    draw_text(frame, 0, y, DONGLE_W, 2, color, line);
    if (second) draw_text(frame, 0, y + 18, DONGLE_W, 2, color, second + 1);
}

// ---- Words -----------------------------------------------------------------------

// As the OLED status screen's (led_status.c) and the device guide's.
static const struct {
    const char *text;
    uint16_t color;
} STATES[] = {
    [LED_STATE_BOOT]                     = {"Starting", AMBER},
    [LED_STATE_SETUP_IDLE]               = {"Press " CONFIG_HOMEHUB_BUTTON_LABEL "\nto set up", AMBER},
    [LED_STATE_BLE_ADVERTISING]          = {"Ready to pair", AMBER},
    [LED_STATE_BLE_CONNECTED]            = {"Pairing", AMBER},
    [LED_STATE_PAIRING_CONFIRM_REQUIRED] = {"Pairing", AMBER},   // dongle_draw_prompt has the screen
    [LED_STATE_WIFI_CONNECTING]          = {"Connecting", BLUE},
    [LED_STATE_WIFI_CONNECTED]           = {"Connecting", BLUE},
    [LED_STATE_AUTH_OK]                  = {"Connecting", BLUE},
    [LED_STATE_VM_SWITCHING]             = {"Connecting", BLUE},
    [LED_STATE_VM_OK]                    = {"Connecting", BLUE},
    [LED_STATE_WS_CONNECTED]             = {"Connected", GREEN},
    [LED_STATE_WS_DISCONNECTED]          = {"Reconnecting", AMBER},
    [LED_STATE_UNPAIRED]                 = {"Not paired", AMBER},
    [LED_STATE_ERROR]                    = {"Error", RED},
    [LED_STATE_DEVICE_RELINK_NEEDED]     = {"Pair again", RED},
    [LED_STATE_DEVICE_WAITING_UNLOCK]    = {"Unlock VM\nin the app", AMBER},
    [LED_STATE_DEVICE_REJECTED]          = {"VM refused\nthis device", RED},
    [LED_STATE_DEVICE_AUTH_UNAVAILABLE]  = {"Reconnecting", AMBER},
    [LED_STATE_VM_PROOF_MISMATCH]        = {"VM check\nfailed", RED},
    [LED_STATE_ATTESTATION_FAILED]       = {"VM check\nfailed", RED},
};

// States that wait for a pairing, which can't finish without an SDK token.
static bool needs_token(const dongle_view_t *v) {
    return v->no_token && (v->state == LED_STATE_SETUP_IDLE || v->state == LED_STATE_BLE_ADVERTISING
                           || v->state == LED_STATE_UNPAIRED || v->state == LED_STATE_DEVICE_RELINK_NEEDED);
}

static void format_rate(char *out, size_t size, uint32_t kbps) {
    if (kbps < 1000) snprintf(out, size, "%" PRIu32 " kb/s", kbps);
    else snprintf(out, size, "%" PRIu32 ".%" PRIu32 " Mb/s", kbps / 1000, kbps % 1000 / 100);
}

static void format_bytes(char *out, size_t size, uint64_t bytes) {
    static const char *const units[] = {"KB", "MB", "GB", "TB"};
    uint64_t tenths = bytes / 100;   // of a KB
    unsigned unit = 0;
    while (tenths >= 10000 && unit < 3) {
        tenths /= 1000;
        unit++;
    }
    snprintf(out, size, "%" PRIu64 ".%u %s", tenths / 10, (unsigned)(tenths % 10), units[unit]);
}

static void format_minutes(char *out, size_t size, uint32_t minutes) {
    uint32_t hours = minutes / 60;
    if (hours >= 24) snprintf(out, size, "%" PRIu32 "d %" PRIu32 "h", hours / 24, hours % 24);
    else if (hours) snprintf(out, size, "%" PRIu32 "h %" PRIu32 "m", hours, minutes % 60);
    else snprintf(out, size, "%" PRIu32 "m", minutes);
}

// ---- Pages -----------------------------------------------------------------------

static void draw_home(uint8_t *frame, const dongle_view_t *v) {
    const char *text = v->state < sizeof(STATES) / sizeof(STATES[0]) ? STATES[v->state].text : NULL;
    draw_text(frame, 0, 0, DONGLE_W, 1, WHITE, v->title[0] ? v->title : "Muse Gadget");
    if (needs_token(v)) {
        draw_big(frame, 11, RED, "SDK token\nneeded");
        draw_text(frame, 0, 49, DONGLE_W, 1, GRAY, "Send it over USB from the");
        draw_text(frame, 0, 61, DONGLE_W, 1, GRAY, "Muse web flasher");
        return;
    }
    if (text) draw_big(frame, 11, STATES[v->state].color, text);
    bool tall = text && strchr(text, '\n');   // both lines of the status: the address goes small

    char line[24];
    int y = tall ? 49 : 36;
    if (!v->online) {
        draw_text(frame, 0, y, DONGLE_W, 1, GRAY, "No Wi-Fi");
        return;
    }
    int right = DONGLE_W;
    if (v->rssi) {
        snprintf(line, sizeof(line), "%d dBm", v->rssi);
        draw_right(frame, y, v->rssi >= -70 ? GREEN : v->rssi >= -80 ? AMBER : RED, line);
        right -= text_width(line, 1) + 6;
    }
    draw_text(frame, 0, y, right, 1, GRAY, v->ssid);
    snprintf(line, sizeof(line), "%u.%u.%u.%u", v->ip[0], v->ip[1], v->ip[2], v->ip[3]);
    bool big = !tall && text_width(line, 2) <= DONGLE_W;
    draw_text(frame, 0, tall ? 61 : 50, DONGLE_W, big ? 2 : 1, WHITE, line);
}

static void draw_traffic(uint8_t *frame, const dongle_view_t *v) {
    enum { TOP = 34, BOTTOM = 74, HEIGHT = BOTTOM - TOP };
    char rate[24], line[32];
    uint32_t peak = 0;
    for (int i = 0; i < DONGLE_HISTORY; i++) {
        if (v->from_kbps[i] > peak) peak = v->from_kbps[i];
        if (v->to_kbps[i] > peak) peak = v->to_kbps[i];
    }
    draw_text(frame, 0, 0, DONGLE_W, 1, GRAY, "Home network");
    format_rate(rate, sizeof(rate), peak);
    snprintf(line, sizeof(line), "peak %s", rate);
    draw_right(frame, 0, GRAY, line);
    draw_text(frame, 0, 12, DONGLE_W, 1, GREEN, "From Muse");
    format_rate(rate, sizeof(rate), v->from_kbps[DONGLE_HISTORY - 1]);
    draw_right(frame, 12, WHITE, rate);
    draw_text(frame, 0, 22, DONGLE_W, 1, BLUE, "To Muse");
    format_rate(rate, sizeof(rate), v->to_kbps[DONGLE_HISTORY - 1]);
    draw_right(frame, 22, WHITE, rate);

    // The busiest second fills the graph, or 100 kb/s on a quiet line.
    uint32_t scale = peak > 100 ? peak : 100;
    int last = 0;
    for (int x = 0; x < DONGLE_HISTORY; x++) {
        int from = (int)((uint64_t)v->from_kbps[x] * HEIGHT / scale);
        int to = (int)((uint64_t)v->to_kbps[x] * (HEIGHT - 1) / scale);
        fill(frame, x, BOTTOM - from, 1, from, GREEN);
        if (x == 0) last = to;
        int low = to < last ? to : last, high = to < last ? last : to;
        fill(frame, x, BOTTOM - 1 - high, 1, high - low + 1, BLUE);
        last = to;
    }
}

static void draw_row(uint8_t *frame, int y, const char *label, const char *value) {
    draw_text(frame, 0, y, DONGLE_W, 1, GRAY, label);
    draw_right(frame, y, WHITE, value);
}

static void draw_device(uint8_t *frame, const dongle_view_t *v) {
    char value[24];
    format_minutes(value, sizeof(value), v->uptime_min);
    draw_row(frame, 0, "Running for", value);
    if (v->online) format_minutes(value, sizeof(value), v->online_min);
    draw_row(frame, 14, "On Wi-Fi for", v->online ? value : "-");
    snprintf(value, sizeof(value), "%u%%", v->memory_pct);
    draw_row(frame, 28, "Memory used", value);
    format_bytes(value, sizeof(value), v->from_bytes);
    draw_row(frame, 42, "From Muse", value);
    format_bytes(value, sizeof(value), v->to_bytes);
    draw_row(frame, 56, "To Muse", value);
}

void dongle_draw_page(uint8_t *frame, const dongle_view_t *view) {
    memset(frame, 0, DONGLE_FRAME_BYTES);
    switch (view->page) {
    case DONGLE_PAGE_TRAFFIC:
        draw_traffic(frame, view);
        break;
    case DONGLE_PAGE_DEVICE:
        draw_device(frame, view);
        break;
    default:
        draw_home(frame, view);
        break;
    }
    // Which page this is, along the bottom edge.
    enum { GAP = 4, MARK = (DONGLE_W - (DONGLE_PAGES - 1) * GAP) / DONGLE_PAGES };
    for (int i = 0; i < DONGLE_PAGES; i++) {
        fill(frame, i * (MARK + GAP), DONGLE_H - 2, MARK, 2, i == view->page ? WHITE : DIM);
    }
}

void dongle_draw_prompt(uint8_t *frame, bool update) {
    fill(frame, 0, 0, DONGLE_W, DONGLE_H, NAVY);
    draw_text(frame, 4, 8, DONGLE_W, 1, WHITE, update ? "Firmware update" : "Pair with Muse");
    draw_text(frame, 4, 26, DONGLE_W, 2, WHITE, "Press " CONFIG_HOMEHUB_BUTTON_LABEL);
    draw_text(frame, 4, 48, DONGLE_W, 2, WHITE, update ? "to update" : "to confirm");
}
