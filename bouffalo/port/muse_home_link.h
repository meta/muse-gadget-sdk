/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#ifdef __cplusplus
extern "C" {
#endif
#if defined(CONFIG_MUSE_HOME_LINK)
/* Called only by the Noise session owner. */
typedef enum { MUSE_TUNNEL_OPEN, MUSE_TUNNEL_BODY, MUSE_TUNNEL_RESET } muse_tunnel_op_t;
typedef bool (*muse_tunnel_emit_fn)(void *, muse_tunnel_op_t, const uint8_t *, size_t);
/* False only when a write fails. A refused, reset or timed-out tunnel is
 * reopened later and never ends the link-control session. */
bool muse_home_link_tick(muse_tunnel_emit_fn emit, void *ctx);
void muse_home_link_response(unsigned status, bool ended);
void muse_home_link_receive(const uint8_t *, size_t, bool ended);
void muse_home_link_server_reset(void);
/* The Noise session ended. */
void muse_home_link_down(void);
bool muse_home_link_connected(void);
cJSON *muse_home_link_status(void);
void muse_discovery_register(cJSON *commands);
cJSON *muse_discovery_command(cJSON *params, const char *id, uint32_t generation);
#else
static inline bool muse_home_link_connected(void)
{
    return false;
}
#endif
#ifdef __cplusplus
}
#endif
