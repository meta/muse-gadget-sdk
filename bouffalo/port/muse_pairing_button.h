#pragma once
#include <stdint.h>
#include "cJSON.h"
#ifdef __cplusplus
extern "C" {
#endif
void muse_pairing_button_init(void);
void muse_pairing_button_request(uint32_t generation);
void muse_pairing_button_confirmed(uint32_t generation);
cJSON *muse_pairing_button_status(void);
#ifdef __cplusplus
}
#endif
