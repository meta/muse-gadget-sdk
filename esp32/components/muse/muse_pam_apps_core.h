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
 * Pure C core for Wave Charm built-in firmware apps (CONFIG_MUSE_PAM_BUILTIN_APPS):
 *   - Expression-evaluating Calculator with brackets, precedence, unary minus,
 *     and implicit multiplication (zero malloc, bounded length and depth)
 *   - INR / USD / THB Currency Converter (Frankfurter ECB rates, THB pivot,
 *     fetch-on-every-open policy with NVS offline cache)
 *   - Shared 466x466 round-safe + edge-to-edge keypad geometry constants
 *
 * Zero LVGL or ESP-IDF dependencies so host tests compile and run it directly.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- Shared 466x466 layout geometry ---------- */

#define MUSE_PAM_APP_SCREEN_W      466
#define MUSE_PAM_APP_SCREEN_H      466
#define MUSE_PAM_APP_CENTER_X      233
#define MUSE_PAM_APP_CENTER_Y      233
#define MUSE_PAM_APP_RADIUS        233

/* Apps menu page (unchanged) */
#define MUSE_PAM_APPS_TITLE_X      163
#define MUSE_PAM_APPS_TITLE_Y      24
#define MUSE_PAM_APPS_TITLE_W      140
#define MUSE_PAM_APPS_TITLE_H      36
#define MUSE_PAM_APPS_CARD_X       93
#define MUSE_PAM_APPS_CARD_W       280
#define MUSE_PAM_APPS_CARD_H       84
#define MUSE_PAM_APPS_CARD_GAP     20
#define MUSE_PAM_APPS_CARD0_Y      138
#define MUSE_PAM_APPS_CARD1_Y      (MUSE_PAM_APPS_CARD0_Y + MUSE_PAM_APPS_CARD_H + MUSE_PAM_APPS_CARD_GAP)

/* Calculator page (edge-to-edge 4x4 quarters + 1x3 exact thirds + full-bleed '=' teal dome;
 * no 'Calculator' label, no back button, all 5 keypad rows identical height) */
#define MUSE_PAM_CALC_EXPR_X       76
#define MUSE_PAM_CALC_EXPR_Y       78
#define MUSE_PAM_CALC_EXPR_W       314
#define MUSE_PAM_CALC_EXPR_H       22
#define MUSE_PAM_CALC_DISP_X       76  /* flush right with expression at x=390 */
#define MUSE_PAM_CALC_DISP_Y       102
#define MUSE_PAM_CALC_DISP_W       314
#define MUSE_PAM_CALC_DISP_H       38

#define MUSE_PAM_CALC_KEY_COLS     4
#define MUSE_PAM_CALC_KEY_ROWS_4   4
#define MUSE_PAM_CALC_KEY_ROWS     5   /* 4 quarter rows + 1 third row, all MUSE_PAM_CALC_KEY_H tall */
#define MUSE_PAM_CALC_ROW4_COLS    3
#define MUSE_PAM_CALC_KEY_GAP_X    6
#define MUSE_PAM_CALC_ROW4_GAP_X   5
#define MUSE_PAM_CALC_KEY_GAP_Y    5
#define MUSE_PAM_CALC_KEY_W        112 /* 4*112 + 3*6 = 466 exact quarters */
#define MUSE_PAM_CALC_ROW4_KEY_W   152 /* 3*152 + 2*5 = 466 exact thirds */
#define MUSE_PAM_CALC_KEY_H        46  /* identical height across all 5 rows */
#define MUSE_PAM_CALC_KEYPAD_X     0
#define MUSE_PAM_CALC_KEYPAD_Y     152
#define MUSE_PAM_CALC_KEYPAD_W     MUSE_PAM_APP_SCREEN_W
#define MUSE_PAM_CALC_TOP4_H       (MUSE_PAM_CALC_KEY_ROWS_4 * MUSE_PAM_CALC_KEY_H + (MUSE_PAM_CALC_KEY_ROWS_4 - 1) * MUSE_PAM_CALC_KEY_GAP_Y) /* 199 */
#define MUSE_PAM_CALC_ROW4_Y       (MUSE_PAM_CALC_KEYPAD_Y + MUSE_PAM_CALC_TOP4_H + MUSE_PAM_CALC_KEY_GAP_Y) /* 356 */
#define MUSE_PAM_CALC_KEYPAD_H     (MUSE_PAM_CALC_KEY_ROWS * MUSE_PAM_CALC_KEY_H + (MUSE_PAM_CALC_KEY_ROWS - 1) * MUSE_PAM_CALC_KEY_GAP_Y) /* 250 -> ends at y=402 */
#define MUSE_PAM_CALC_EQ_Y         (MUSE_PAM_CALC_ROW4_Y + MUSE_PAM_CALC_KEY_H + MUSE_PAM_CALC_KEY_GAP_Y) /* 407 */
#define MUSE_PAM_CALC_EQ_H         (MUSE_PAM_APP_SCREEN_H - MUSE_PAM_CALC_EQ_Y) /* 59 -> fills to bottom curve y=466 */
#define MUSE_PAM_CALC_EDGE_INSET_X 16  /* inward label offset for outer bottom row (., backspace) */

/* Currency page (edge-to-edge 3x4 keypad, flat top, black gutters, no back button) */
#define MUSE_PAM_CURR_PILL_Y       88
#define MUSE_PAM_CURR_PILL_W       76
#define MUSE_PAM_CURR_PILL_H       30
#define MUSE_PAM_CURR_FROM_PILL_X  64
#define MUSE_PAM_CURR_TO_PILL_X    (MUSE_PAM_APP_SCREEN_W - MUSE_PAM_CURR_FROM_PILL_X - MUSE_PAM_CURR_PILL_W) /* 326 */

#define MUSE_PAM_CURR_AMT_Y        124
#define MUSE_PAM_CURR_AMT_W        140
#define MUSE_PAM_CURR_AMT_H        34
#define MUSE_PAM_CURR_FROM_AMT_X   64  /* flush left with FROM pill */
#define MUSE_PAM_CURR_TO_AMT_X     (MUSE_PAM_APP_SCREEN_W - MUSE_PAM_CURR_FROM_AMT_X - MUSE_PAM_CURR_AMT_W) /* 262, flush right with TO pill */

#define MUSE_PAM_CURR_SWAP_SIZE    36
#define MUSE_PAM_CURR_SWAP_X       ((MUSE_PAM_APP_SCREEN_W - MUSE_PAM_CURR_SWAP_SIZE) / 2) /* 215 */
#define MUSE_PAM_CURR_SWAP_Y       123 /* center y=141 matches amount midpoint */

#define MUSE_PAM_CURR_KEY_COLS     3
#define MUSE_PAM_CURR_KEY_ROWS     4
#define MUSE_PAM_CURR_KEY_GAP_X    5
#define MUSE_PAM_CURR_KEY_GAP_Y    5
#define MUSE_PAM_CURR_KEY_W        152 /* 3*152 + 2*5 = 466 exact */
#define MUSE_PAM_CURR_KEY_H        49
#define MUSE_PAM_CURR_KEYPAD_X     0
#define MUSE_PAM_CURR_KEYPAD_Y     172
#define MUSE_PAM_CURR_KEYPAD_W     MUSE_PAM_APP_SCREEN_W
#define MUSE_PAM_CURR_KEYPAD_H     (MUSE_PAM_CURR_KEY_ROWS * MUSE_PAM_CURR_KEY_H + (MUSE_PAM_CURR_KEY_ROWS - 1) * MUSE_PAM_CURR_KEY_GAP_Y) /* 211 -> ends at y=383 */
#define MUSE_PAM_CURR_EDGE_INSET_X 14  /* inward label offset for outer bottom corners (C, backspace) */
#define MUSE_PAM_CURR_ZERO_OFS_Y   -8  /* nudge '0' up to center '0' + 'hold .' hint */

#define MUSE_PAM_CURR_RATE_X       108
#define MUSE_PAM_CURR_RATE_Y       395 /* 12 px pure-black gap below keypad (y=383) */
#define MUSE_PAM_CURR_RATE_W       250
#define MUSE_PAM_CURR_RATE_H       18
#define MUSE_PAM_CURR_DATE_X       133
#define MUSE_PAM_CURR_DATE_Y       414
#define MUSE_PAM_CURR_DATE_W       200
#define MUSE_PAM_CURR_DATE_H       16

/* Gesture routing rule: swipe-right always navigates back (no rollers remain). */
static inline bool muse_pam_apps_gesture_back_allowed(bool dir_is_right)
{
    return dir_is_right;
}

/* ---------- Palette ---------- */

#define MUSE_PAM_COLOR_BG          0x000000u
#define MUSE_PAM_COLOR_SURFACE     0x1c1c22u
#define MUSE_PAM_COLOR_TEAL_BG     0x0e4f61u /* muted teal pill bg matching MUSE_HC_COLOR_APPS */
#define MUSE_PAM_COLOR_TEAL        0x0891b2u /* filled teal accent (swap circle, calc '=') */
#define MUSE_PAM_COLOR_TEAL_TEXT   0x22d3eeu /* crisp readable teal text on black / dark teal */
#define MUSE_PAM_COLOR_KEY_NUM     0x1c1c22u /* flat dark keypad cell against pure-black gutters */
#define MUSE_PAM_COLOR_KEY_FN      0x1c1c22u
#define MUSE_PAM_COLOR_KEY_OP      0x0891b2u /* matches MUSE_HC_COLOR_APPS */
#define MUSE_PAM_COLOR_KEY_EQ      0x7c3aedu /* apps menu Calculator badge */
#define MUSE_PAM_COLOR_KEY_PRESSED 0x343440u
#define MUSE_PAM_COLOR_TEXT        0xf5f4fau
#define MUSE_PAM_COLOR_DIM         0x968fafu
#define MUSE_PAM_COLOR_ACCENT      0xa78bfau
#define MUSE_PAM_COLOR_WARN        0xf59e0bu /* orange 'C' label */
#define MUSE_PAM_COLOR_DANGER      0xef4444u /* red backspace icon only (dark cell bg) */
#define MUSE_PAM_COLOR_DIV         0x2d2d38u

/* ---------- Calculator (expression evaluator with brackets) ---------- */

#define MUSE_CALC_EXPR_CAP         64  /* max 63 typed chars + NUL */
#define MUSE_CALC_DISP_CAP         64
#define MUSE_CALC_MAX_DEPTH        16  /* max nested parenthesis depth */
#define MUSE_CALC_SIG_DIGITS       10

typedef enum {
    MUSE_CALC_KEY_CLEAR = 0,
    MUSE_CALC_KEY_LPAREN,
    MUSE_CALC_KEY_RPAREN,
    MUSE_CALC_KEY_DIV,
    MUSE_CALC_KEY_7,
    MUSE_CALC_KEY_8,
    MUSE_CALC_KEY_9,
    MUSE_CALC_KEY_MUL,
    MUSE_CALC_KEY_4,
    MUSE_CALC_KEY_5,
    MUSE_CALC_KEY_6,
    MUSE_CALC_KEY_SUB,
    MUSE_CALC_KEY_1,
    MUSE_CALC_KEY_2,
    MUSE_CALC_KEY_3,
    MUSE_CALC_KEY_ADD,
    MUSE_CALC_KEY_BACKSPACE,
    MUSE_CALC_KEY_0,
    MUSE_CALC_KEY_DOT,
    MUSE_CALC_KEY_EQ,
} muse_calc_key_t;

typedef struct {
    char expr[MUSE_CALC_EXPR_CAP];
    char last_expr[MUSE_CALC_EXPR_CAP + 3]; /* "<expr> =" shown after '=' */
    char result[MUSE_CALC_DISP_CAP];
    bool showing_result;
    bool error;
} muse_calc_t;

void muse_calc_init(muse_calc_t *c);
void muse_calc_press(muse_calc_t *c, muse_calc_key_t key);
const char *muse_calc_expr_line(const muse_calc_t *c);
const char *muse_calc_display(const muse_calc_t *c);
bool muse_calc_eval_expr(const char *expr, double *out);
void muse_calc_format_number(double v, char *out, size_t cap);

/* ---------- Currency converter (INR / USD / THB) ---------- */

#define MUSE_CURR_RATE_SCALE       1000000LL
#define MUSE_CURR_JSON_MAX         1024
#define MUSE_CURR_AMOUNT_CAP       16
#define MUSE_CURR_AMOUNT_MAX_CHARS 12
#define MUSE_CURR_DATE_CAP         11 /* "YYYY-MM-DD\0" */
#define MUSE_CURR_URL              "https://api.frankfurter.dev/v1/latest?base=THB&symbols=INR,USD"
#define MUSE_CURR_NVS_NS           "pam_apps"

/* Currency cycle order: THB -> INR -> USD -> THB */
typedef enum {
    MUSE_CURR_THB = 0,
    MUSE_CURR_INR = 1,
    MUSE_CURR_USD = 2,
    MUSE_CURR_COUNT = 3,
} muse_curr_code_t;

typedef enum {
    MUSE_CURR_KEY_7 = 0,
    MUSE_CURR_KEY_8,
    MUSE_CURR_KEY_9,
    MUSE_CURR_KEY_4,
    MUSE_CURR_KEY_5,
    MUSE_CURR_KEY_6,
    MUSE_CURR_KEY_1,
    MUSE_CURR_KEY_2,
    MUSE_CURR_KEY_3,
    MUSE_CURR_KEY_CLEAR,
    MUSE_CURR_KEY_0,
    MUSE_CURR_KEY_BACKSPACE,
    MUSE_CURR_KEY_DOT, /* inserted via hold on '0' */
} muse_curr_key_t;

typedef struct {
    int64_t inr_per_thb_e6;
    int64_t usd_per_thb_e6;
    char date[MUSE_CURR_DATE_CAP]; /* "YYYY-MM-DD" */
    int64_t fetched_epoch;         /* UTC Unix seconds, 0 if clock unsynced */
    bool valid;
} muse_curr_rates_t;

typedef struct {
    muse_curr_code_t from;
    muse_curr_code_t to;
    char amount[MUSE_CURR_AMOUNT_CAP];
} muse_curr_t;

const char *muse_curr_code_name(muse_curr_code_t code);
void muse_curr_init(muse_curr_t *c);
void muse_curr_press(muse_curr_t *c, muse_curr_key_t key);
/* Hold '0' action: inserts a single decimal point (no-op if already present). */
void muse_curr_hold_zero(muse_curr_t *c);

/* Currency '0' key event-ordering helper (used with LV_BUTTONMATRIX_CTRL_CLICK_TRIG
 * so '0' fires VALUE_CHANGED on release, never on press-down before LONG_PRESSED). */
typedef struct {
    bool zero_long_pressed;
} muse_curr_zero_gate_t;

static inline void muse_curr_zero_on_pressed(muse_curr_zero_gate_t *g)
{
    if (g) g->zero_long_pressed = false;
}

static inline void muse_curr_zero_on_long_press(muse_curr_zero_gate_t *g, muse_curr_t *c)
{
    if (!g) return;
    muse_curr_hold_zero(c);
    g->zero_long_pressed = true;
}

/* Returns true if the VALUE_CHANGED event for '0' should type '0'. */
static inline bool muse_curr_zero_on_release_key(muse_curr_zero_gate_t *g)
{
    if (!g) return true;
    if (g->zero_long_pressed) {
        g->zero_long_pressed = false;
        return false;
    }
    return true;
}
/* Direct setters enforce never-same-currency: if target == other, sides swap. */
void muse_curr_set_from(muse_curr_t *c, muse_curr_code_t code);
void muse_curr_set_to(muse_curr_t *c, muse_curr_code_t code);
/* Cycle through THB -> INR -> USD -> THB; never produces same-currency pair
 * (if next code equals the other side, the other side takes the previous code). */
void muse_curr_cycle_from(muse_curr_t *c);
void muse_curr_cycle_to(muse_curr_t *c);
void muse_curr_swap(muse_curr_t *c);

/* Fetch-on-every-open policy: returns true whenever Wi-Fi is connected and no
 * fetch is already in flight. */
static inline bool muse_curr_should_fetch_on_open(bool wifi_connected, bool already_fetching)
{
    return wifi_connected && !already_fetching;
}

/* Parse amount entry string (empty, ".", trailing dot all handled cleanly). */
double muse_curr_parse_amount(const char *s);

/* Compute conversion factor from -> to via THB pivot. Returns false when
 * from != to and rates are missing or invalid. */
bool muse_curr_pair_rate(const muse_curr_rates_t *r, muse_curr_code_t from,
                         muse_curr_code_t to, double *rate_out);

/* Convert current amount. Returns false when rates are unavailable for pair. */
bool muse_curr_convert(const muse_curr_t *c, const muse_curr_rates_t *r, double *out);

/* Decimals for converted display: 0 when 0 or |v| >= 1000, else 2. */
int muse_curr_converted_decimals(double v);

/* Format money value with thousands separators and fixed decimals (e.g. "2,739.40" or "3,380"). */
void muse_curr_format_money(double v, int decimals, char *out, size_t cap);

/* Format entered amount with thousands separators while preserving active dot/decimals. */
void muse_curr_format_entry(const char *raw, char *out, size_t cap);

/* Format the single-unit rate line, e.g. "1 THB = 2.7394 INR". */
bool muse_curr_format_rate_line(const muse_curr_rates_t *r, muse_curr_code_t from,
                                muse_curr_code_t to, char *out, size_t cap);

/* Format combined rate + short date line ("1 THB = 2.7394 INR • 24 Dec") and
 * compact honest age/offline/updating status line for the two-line footer. */
bool muse_curr_format_footer(const muse_curr_rates_t *r, muse_curr_code_t from,
                             muse_curr_code_t to, int64_t now_epoch,
                             bool wifi_connected, bool fetching,
                             const char *fetch_err,
                             char *line1, size_t line1_cap,
                             char *line2, size_t line2_cap);

/* Strict bounded parser for Frankfurter v1 THB->INR,USD JSON response.
 * Does not modify *out on failure. */
bool muse_curr_parse_frankfurter(const char *json, size_t len, int64_t now_epoch,
                                 muse_curr_rates_t *out, char *err, size_t err_cap);

/* Format "YYYY-MM-DD" as "24 Dec". Returns false if date string is invalid. */
bool muse_curr_format_short_date(const char *iso_date, char *out, size_t cap);

/* Format honest status/age line (never invents an age when clock unsynced). */
void muse_curr_format_status(const muse_curr_rates_t *r, int64_t now_epoch,
                             bool wifi_connected, bool fetching,
                             const char *fetch_err, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
