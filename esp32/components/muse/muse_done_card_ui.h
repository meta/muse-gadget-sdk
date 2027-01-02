/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0.
 */
#pragma once

#include <stdbool.h>
#include "lvgl.h"
#include "muse_done_card.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Any task: validates the typed payload and queues the card (latest only).
 * subline may be NULL. Returns the reason on refusal; a refused card changes nothing. */
muse_done_err_t muse_done_card_receive(const char *type, const char *main_text, const char *subline);
/* Any task: drops a showing or waiting card (account or server change). */
void muse_done_card_forget(void);
/* LVGL task: builds the hidden overlay on parent (the top layer), w x h. */
void muse_done_card_build(lv_obj_t *parent, int w, int h);
/* LVGL task, every UI tick: shows, times out and hides the overlay. */
void muse_done_card_tick(const muse_done_guards_t *guards);

#ifdef __cplusplus
}
#endif
