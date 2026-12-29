/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

uint32_t muse_work_status_epoch(void);
bool muse_work_status_receive(const char *json, uint32_t epoch);
void muse_work_status_forget(void);
lv_obj_t *muse_work_status_build(lv_obj_t *tileview);
void muse_work_status_tick(void);
bool muse_work_status_request_refresh(bool locked, bool in_call, bool recording);

#ifdef __cplusplus
}
#endif
