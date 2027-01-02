#pragma once
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    MUSE_CONTROL_OTHER,
    MUSE_CONTROL_REGISTERED,
    MUSE_CONTROL_REJECTED,
    MUSE_CONTROL_UNPAIRED
} muse_control_event_t;
/* Classification mirrors official link_client._handle; no transport effects. */
muse_control_event_t muse_control_classify(const cJSON *message,const char *registration_id);
/* Official ESP32 heartbeat eligibility: exact registered response, no error
 * member. Each transport session owns fresh sent/deadline state. */
bool muse_control_heartbeat_registered(const cJSON *message,const char *registration_id);
bool muse_control_heartbeat_due(bool registered,bool sent,uint64_t now_us,uint64_t last_sent_us);
#ifdef __cplusplus
}
#endif
