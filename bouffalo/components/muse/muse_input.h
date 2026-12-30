#pragma once
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void muse_input_init(void);
void muse_input_pairing(bool pending);
void muse_input_cancel(void);
bool muse_input_capture_allowed(uint32_t epoch);
cJSON *muse_input_status(void);
#ifdef __cplusplus
}
#endif
