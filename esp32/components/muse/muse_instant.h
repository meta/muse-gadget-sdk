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

#pragma once

/*
 * Instant voice actions (Wave Charm, CONFIG_MUSE_PAM_BUILTIN_APPS): a strict,
 * whole-utterance matcher for a few simple spoken requests the puck can answer
 * without waiting for Muse:
 *   - arithmetic with one binary operation ("200 times 19")
 *   - INR / USD / THB conversion from the cached rates ("500 baht in rupees")
 *   - brightness ("brightness 50 percent", "dimmer", "brighter")
 *
 * Pure C, no heap, no global state, no ESP-IDF or LVGL, safe from any task.
 * Anything that is not an exact match, or cannot be formatted, is not an
 * instant action: the caller leaves the existing Muse flow untouched.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "muse_pam_apps_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MUSE_INSTANT_NONE = 0,
    MUSE_INSTANT_CALC,
    MUSE_INSTANT_FX,
    MUSE_INSTANT_BRIGHT,
} muse_instant_kind_t;

#define MUSE_INSTANT_BRIGHT_STEP 20   /* "dimmer" / "brighter", in percent */
#define MUSE_INSTANT_LINE_CAP    96   /* a comfortable caller buffer for muse_instant_format() */

typedef struct {
    muse_instant_kind_t kind;
    double a;                  /* CALC: left operand; FX: amount; BRIGHT: value (absolute, or the step) */
    double b;                  /* CALC: right operand */
    char op;                   /* CALC: + - * /   BRIGHT: '=' absolute, '+' or '-' relative */
    muse_curr_code_t from, to; /* FX */
} muse_instant_t;

/* True only on a strict whole-utterance match; *out is written only then. */
bool muse_instant_match(const char *utterance, muse_instant_t *out);

/* Formats the on-screen line ("200 x 19 = 3,800", "500 THB = 1,370 INR",
 * "Brightness 50%"). An FX line is followed by "\n" and the rates' own status
 * line (muse_curr_format_status: the date and age, honest about a missing
 * clock). False on any error (divide by zero, invalid rates, no room): the
 * caller then falls through to Muse. A relative BRIGHT has no level to show:
 * set m->a to muse_instant_bright_target() and m->op to '=' first. */
bool muse_instant_format(const muse_instant_t *m, const muse_curr_rates_t *rates, int64_t now_epoch,
                         char *out, size_t cap);

/* The brightness a BRIGHT match asks for, given the current level and the
 * lowest allowed one: clamped to min..100. */
int muse_instant_bright_target(const muse_instant_t *m, int current, int min_pct);

/* Defined in muse_pam_apps_ui.c: a copy of the cached currency rates (loaded
 * from NVS once, never fetched). True when they are valid. Any task. */
bool muse_pam_fx_rates(muse_curr_rates_t *out);

#ifdef __cplusplus
}
#endif
