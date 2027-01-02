/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define MUSE_TUNNEL_MTU 1280
typedef void (*muse_packet_fn)(const uint8_t *, size_t, void *);
/* Validate the entire batch before forwarding anything. One zero byte is pong. */
bool muse_tunnel_decode(const uint8_t *data, size_t length, muse_packet_fn deliver, void *ctx);
