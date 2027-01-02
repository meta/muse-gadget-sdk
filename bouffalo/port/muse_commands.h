#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint64_t uptime_ms;
    uint32_t free_heap;
    bool wifi;
} muse_health_t;
/* Owned JSON values; NULL indicates allocation failure. */
cJSON *muse_commands_schema(void);
cJSON *muse_commands_invoke(const cJSON *command, const cJSON *params,
                            const muse_health_t *health);
#ifdef __cplusplus
}
#endif
