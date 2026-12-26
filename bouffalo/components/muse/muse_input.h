#pragma once
#include "cJSON.h"
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
void muse_input_init(void);
void muse_input_simulate(bool pressed);
void muse_input_boot_state(bool pressed);
void muse_input_pairing(bool pending);
void muse_input_cancel(void);
cJSON *muse_input_status(void);
#ifdef __cplusplus
}
#endif
