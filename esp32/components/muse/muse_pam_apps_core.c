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

#include "muse_pam_apps_core.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Number formatting ---------- */

static void trim_trailing_zeros(char *buf, size_t cap)
{
    char *exp_ptr = strchr(buf, 'e');
    if (!exp_ptr) {
        exp_ptr = strchr(buf, 'E');
    }
    char exp_tail[16] = "";
    if (exp_ptr) {
        snprintf(exp_tail, sizeof(exp_tail), "%s", exp_ptr);
        *exp_ptr = '\0';
        if (exp_tail[0] == 'E') {
            exp_tail[0] = 'e';
        }
        if (exp_tail[1] == '+') {
            char *d = exp_tail + 2;
            while (*d == '0' && d[1] != '\0') d++;
            memmove(exp_tail + 1, d, strlen(d) + 1);
        } else if (exp_tail[1] == '-') {
            char *d = exp_tail + 2;
            while (*d == '0' && d[1] != '\0') d++;
            memmove(exp_tail + 2, d, strlen(d) + 1);
        }
    }
    char *dot = strchr(buf, '.');
    if (dot) {
        char *end = buf + strlen(buf);
        while (end > dot + 1 && end[-1] == '0') {
            end--;
        }
        if (end == dot + 1 && end[-1] == '.') {
            end--;
        }
        *end = '\0';
    }
    if (exp_tail[0]) {
        size_t cur = strlen(buf);
        if (cur < cap) {
            snprintf(buf + cur, cap - cur, "%s", exp_tail);
        }
    }
}

void muse_calc_format_number(double v, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    if (!isfinite(v)) {
        snprintf(out, cap, "Error");
        return;
    }
    if (v == 0.0 || fabs(v) < 1e-14) {
        snprintf(out, cap, "0");
        return;
    }
    char tmp[32];
    double av = fabs(v);
    if (av >= 1e10 || (av > 0.0 && av < 1e-6)) {
        snprintf(tmp, sizeof(tmp), "%.6e", v);
    } else {
        snprintf(tmp, sizeof(tmp), "%.*g", MUSE_CALC_SIG_DIGITS, v);
        if (strchr(tmp, 'e') || strchr(tmp, 'E')) {
            int int_digits = (av >= 1.0) ? (int)floor(log10(av)) + 1 : 1;
            int frac_digits = MUSE_CALC_SIG_DIGITS - int_digits;
            if (frac_digits < 0) frac_digits = 0;
            snprintf(tmp, sizeof(tmp), "%.*f", frac_digits, v);
        }
    }
    trim_trailing_zeros(tmp, sizeof(tmp));
    if (strcmp(tmp, "-0") == 0) {
        snprintf(out, cap, "0");
        return;
    }
    snprintf(out, cap, "%s", tmp);
}

/* ---------- Bounded recursive-descent expression parser ----------
 *
 * Grammar (zero heap allocation, max depth MUSE_CALC_MAX_DEPTH):
 *   expr    := term ( ('+' | '-') term )*
 *   term    := unary ( ('x' | '*' | '/') unary | IMPLICIT_MUL )*
 *   unary   := ('+' | '-') unary | primary
 *   primary := NUMBER | '(' expr ')'
 *
 * Implicit multiplication triggers when a primary/parenthesized group is
 * immediately followed by '(' or a digit/dot (e.g. 2(3+4), (1+2)(3), (2+3)4).
 */

typedef struct {
    const char *p;
    int depth;
    bool ok;
} calc_parser_t;

static void cp_ws(calc_parser_t *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t') {
        ps->p++;
    }
}

static bool cp_parse_expr(calc_parser_t *ps, double *out);

static bool cp_parse_number(calc_parser_t *ps, double *out)
{
    const char *start = ps->p;
    bool saw_digit = false;
    bool saw_dot = false;
    while (isdigit((unsigned char)*ps->p) || *ps->p == '.') {
        if (*ps->p == '.') {
            if (saw_dot) {
                ps->ok = false; /* reject 1.2.3 */
                return false;
            }
            saw_dot = true;
        } else {
            saw_digit = true;
        }
        ps->p++;
    }
    if (!saw_digit) {
        ps->ok = false;
        return false;
    }
    /* Reject stray scientific notation embedded from formatted result? No,
     * allow 'e'/'E' only if formed cleanly so chaining after 1e12 works! */
    if (*ps->p == 'e' || *ps->p == 'E') {
        const char *exp_start = ps->p++;
        if (*ps->p == '+' || *ps->p == '-') ps->p++;
        bool exp_digit = false;
        while (isdigit((unsigned char)*ps->p)) {
            exp_digit = true;
            ps->p++;
        }
        if (!exp_digit) {
            ps->p = exp_start;
            ps->ok = false;
            return false;
        }
    }
    size_t len = (size_t)(ps->p - start);
    if (len == 0 || len >= 40) {
        ps->ok = false;
        return false;
    }
    char buf[40];
    memcpy(buf, start, len);
    buf[len] = '\0';
    errno = 0;
    char *end = NULL;
    double v = strtod(buf, &end);
    if (errno != 0 || !end || *end != '\0' || !isfinite(v)) {
        ps->ok = false;
        return false;
    }
    *out = v;
    return true;
}

static bool cp_parse_primary(calc_parser_t *ps, double *out)
{
    cp_ws(ps);
    if (*ps->p == '(') {
        if (ps->depth >= MUSE_CALC_MAX_DEPTH) {
            ps->ok = false;
            return false;
        }
        ps->p++;
        ps->depth++;
        double inner = 0.0;
        if (!cp_parse_expr(ps, &inner)) {
            return false;
        }
        cp_ws(ps);
        if (*ps->p != ')') {
            ps->ok = false;
            return false;
        }
        ps->p++;
        ps->depth--;
        *out = inner;
        return true;
    }
    if (isdigit((unsigned char)*ps->p) || *ps->p == '.') {
        return cp_parse_number(ps, out);
    }
    ps->ok = false;
    return false;
}

static bool cp_parse_unary(calc_parser_t *ps, double *out)
{
    cp_ws(ps);
    if (*ps->p == '+' || *ps->p == '-') {
        char sign = *ps->p++;
        if (ps->depth >= MUSE_CALC_MAX_DEPTH) {
            ps->ok = false;
            return false;
        }
        ps->depth++;
        double v = 0.0;
        bool ok = cp_parse_unary(ps, &v);
        ps->depth--;
        if (!ok) return false;
        *out = (sign == '-') ? -v : v;
        if (*out == 0.0) *out = 0.0;
        return true;
    }
    return cp_parse_primary(ps, out);
}

static bool cp_parse_term(calc_parser_t *ps, double *out)
{
    double lhs = 0.0;
    if (!cp_parse_unary(ps, &lhs)) {
        return false;
    }
    for (;;) {
        cp_ws(ps);
        char ch = *ps->p;
        if (ch == 'x' || ch == '*' || ch == '/') {
            ps->p++;
            double rhs = 0.0;
            if (!cp_parse_unary(ps, &rhs)) {
                return false;
            }
            if (ch == '/') {
                if (rhs == 0.0) {
                    ps->ok = false;
                    return false;
                }
                lhs /= rhs;
            } else {
                lhs *= rhs;
            }
        } else if (ch == '(' || isdigit((unsigned char)ch) || ch == '.') {
            /* Implicit multiplication: 2(3+4), (1+2)(3), (2+3)4. */
            double rhs = 0.0;
            if (!cp_parse_primary(ps, &rhs)) {
                return false;
            }
            lhs *= rhs;
        } else {
            break;
        }
        if (!isfinite(lhs) || fabs(lhs) >= 1e100) {
            ps->ok = false;
            return false;
        }
    }
    *out = lhs;
    return true;
}

static bool cp_parse_expr(calc_parser_t *ps, double *out)
{
    double lhs = 0.0;
    if (!cp_parse_term(ps, &lhs)) {
        return false;
    }
    for (;;) {
        cp_ws(ps);
        char ch = *ps->p;
        if (ch == '+' || ch == '-') {
            ps->p++;
            double rhs = 0.0;
            if (!cp_parse_term(ps, &rhs)) {
                return false;
            }
            lhs = (ch == '+') ? (lhs + rhs) : (lhs - rhs);
            if (!isfinite(lhs) || fabs(lhs) >= 1e100) {
                ps->ok = false;
                return false;
            }
        } else {
            break;
        }
    }
    *out = (lhs == 0.0) ? 0.0 : lhs;
    return true;
}

bool muse_calc_eval_expr(const char *expr, double *out)
{
    if (!expr || !out) {
        return false;
    }
    size_t len = strlen(expr);
    if (len == 0 || len >= MUSE_CALC_EXPR_CAP) {
        return false;
    }
    calc_parser_t ps = { .p = expr, .depth = 0, .ok = true };
    double val = 0.0;
    if (!cp_parse_expr(&ps, &val)) {
        return false;
    }
    cp_ws(&ps);
    if (*ps.p != '\0' || !ps.ok || !isfinite(val)) {
        return false;
    }
    *out = (val == 0.0) ? 0.0 : val;
    return true;
}

/* ---------- Calculator interactive state machine ---------- */

void muse_calc_init(muse_calc_t *c)
{
    if (!c) {
        return;
    }
    memset(c, 0, sizeof(*c));
    snprintf(c->result, sizeof(c->result), "0");
}

static bool is_op_char(char ch)
{
    return ch == '+' || ch == '-' || ch == 'x' || ch == '/';
}

static bool current_number_has_dot(const char *expr)
{
    size_t len = strlen(expr);
    for (size_t i = len; i > 0; i--) {
        char ch = expr[i - 1];
        if (ch == '.') {
            return true;
        }
        if (!isdigit((unsigned char)ch)) {
            break;
        }
    }
    return false;
}

static void calc_append_char(muse_calc_t *c, char ch)
{
    size_t len = strlen(c->expr);
    if (len + 1 >= MUSE_CALC_EXPR_CAP) {
        return; /* bounded cap */
    }
    c->expr[len] = ch;
    c->expr[len + 1] = '\0';
}

static void calc_append_token(muse_calc_t *c, char ch, bool starts_fresh_after_eq)
{
    if (c->error) {
        if (starts_fresh_after_eq) {
            muse_calc_init(c);
        } else {
            return;
        }
    } else if (c->showing_result) {
        if (starts_fresh_after_eq) {
            c->expr[0] = '\0';
            c->last_expr[0] = '\0';
            c->showing_result = false;
        } else {
            /* Operator continues from the displayed result. */
            snprintf(c->expr, sizeof(c->expr), "%s", c->result);
            c->last_expr[0] = '\0';
            c->showing_result = false;
        }
    }
    if (ch == '.' && current_number_has_dot(c->expr)) {
        return;
    }
    calc_append_char(c, ch);
}

void muse_calc_press(muse_calc_t *c, muse_calc_key_t key)
{
    if (!c) {
        return;
    }
    switch (key) {
    case MUSE_CALC_KEY_CLEAR:
        muse_calc_init(c);
        break;
    case MUSE_CALC_KEY_0: calc_append_token(c, '0', true); break;
    case MUSE_CALC_KEY_1: calc_append_token(c, '1', true); break;
    case MUSE_CALC_KEY_2: calc_append_token(c, '2', true); break;
    case MUSE_CALC_KEY_3: calc_append_token(c, '3', true); break;
    case MUSE_CALC_KEY_4: calc_append_token(c, '4', true); break;
    case MUSE_CALC_KEY_5: calc_append_token(c, '5', true); break;
    case MUSE_CALC_KEY_6: calc_append_token(c, '6', true); break;
    case MUSE_CALC_KEY_7: calc_append_token(c, '7', true); break;
    case MUSE_CALC_KEY_8: calc_append_token(c, '8', true); break;
    case MUSE_CALC_KEY_9: calc_append_token(c, '9', true); break;
    case MUSE_CALC_KEY_DOT:
        if (c->error || c->showing_result) {
            muse_calc_init(c);
        }
        if (current_number_has_dot(c->expr)) {
            return;
        }
        calc_append_char(c, '.');
        break;
    case MUSE_CALC_KEY_LPAREN:
        calc_append_token(c, '(', true);
        break;
    case MUSE_CALC_KEY_RPAREN:
        if (c->error || c->showing_result) {
            return;
        }
        if (c->expr[0] == '\0') {
            return;
        }
        calc_append_char(c, ')');
        break;
    case MUSE_CALC_KEY_ADD:
    case MUSE_CALC_KEY_SUB:
    case MUSE_CALC_KEY_MUL:
    case MUSE_CALC_KEY_DIV: {
        char op = (key == MUSE_CALC_KEY_ADD) ? '+' :
                  (key == MUSE_CALC_KEY_SUB) ? '-' :
                  (key == MUSE_CALC_KEY_MUL) ? 'x' : '/';
        if (c->error) {
            return;
        }
        if (c->showing_result) {
            calc_append_token(c, op, false);
            return;
        }
        size_t len = strlen(c->expr);
        if (len > 0 && is_op_char(c->expr[len - 1]) && op != '-') {
            /* Replace trailing operator (but allow '-' for unary minus like 5x-2). */
            c->expr[len - 1] = op;
            return;
        }
        if (len == 0 && op != '-') {
            /* Start with 0+ / 0x / 0/ only if user really wants? Wait: keep clean. */
            calc_append_char(c, '0');
        }
        calc_append_char(c, op);
        break;
    }
    case MUSE_CALC_KEY_BACKSPACE: {
        if (c->error || c->showing_result) {
            /* Return to editing the expression text with last char removed. */
            c->error = false;
            c->showing_result = false;
            c->last_expr[0] = '\0';
        }
        size_t len = strlen(c->expr);
        if (len > 0) {
            c->expr[len - 1] = '\0';
        }
        if (c->expr[0] == '\0') {
            snprintf(c->result, sizeof(c->result), "0");
        }
        break;
    }
    case MUSE_CALC_KEY_EQ: {
        if (c->expr[0] == '\0') {
            return;
        }
        snprintf(c->last_expr, sizeof(c->last_expr), "%s =", c->expr);
        double val = 0.0;
        if (muse_calc_eval_expr(c->expr, &val)) {
            muse_calc_format_number(val, c->result, sizeof(c->result));
            c->error = (strcmp(c->result, "Error") == 0);
        } else {
            snprintf(c->result, sizeof(c->result), "Error");
            c->error = true;
        }
        c->showing_result = true;
        break;
    }
    }
}

const char *muse_calc_expr_line(const muse_calc_t *c)
{
    if (!c) return "";
    if (c->showing_result) {
        return c->last_expr;
    }
    return c->expr[0] ? c->expr : "";
}

const char *muse_calc_display(const muse_calc_t *c)
{
    if (!c) return "0";
    if (c->showing_result) {
        return c->result;
    }
    return c->expr[0] ? c->expr : "0";
}

/* ---------- Currency converter (INR / USD / THB) ---------- */

const char *muse_curr_code_name(muse_curr_code_t code)
{
    switch (code) {
    case MUSE_CURR_THB: return "THB";
    case MUSE_CURR_INR: return "INR";
    case MUSE_CURR_USD: return "USD";
    default: return "THB";
    }
}

void muse_curr_init(muse_curr_t *c)
{
    if (!c) {
        return;
    }
    c->from = MUSE_CURR_THB;
    c->to = MUSE_CURR_INR;
    snprintf(c->amount, sizeof(c->amount), "0");
}

static void curr_append_digit(muse_curr_t *c, char ch)
{
    size_t len = strlen(c->amount);
    if (strcmp(c->amount, "0") == 0) {
        c->amount[0] = ch;
        c->amount[1] = '\0';
        return;
    }
    const char *dot = strchr(c->amount, '.');
    if (dot && strlen(dot + 1) >= 2) {
        return;
    }
    if (len >= MUSE_CURR_AMOUNT_MAX_CHARS || len + 1 >= sizeof(c->amount)) {
        return;
    }
    c->amount[len] = ch;
    c->amount[len + 1] = '\0';
}

void muse_curr_press(muse_curr_t *c, muse_curr_key_t key)
{
    if (!c) {
        return;
    }
    switch (key) {
    case MUSE_CURR_KEY_CLEAR:
        snprintf(c->amount, sizeof(c->amount), "0");
        break;
    case MUSE_CURR_KEY_BACKSPACE: {
        size_t len = strlen(c->amount);
        if (len <= 1) {
            snprintf(c->amount, sizeof(c->amount), "0");
        } else {
            c->amount[len - 1] = '\0';
        }
        break;
    }
    case MUSE_CURR_KEY_DOT:
        if (!strchr(c->amount, '.')) {
            size_t len = strlen(c->amount);
            if (len == 0) {
                snprintf(c->amount, sizeof(c->amount), "0.");
            } else if (len < MUSE_CURR_AMOUNT_MAX_CHARS && len + 1 < sizeof(c->amount)) {
                c->amount[len] = '.';
                c->amount[len + 1] = '\0';
            }
        }
        break;
    case MUSE_CURR_KEY_0: curr_append_digit(c, '0'); break;
    case MUSE_CURR_KEY_1: curr_append_digit(c, '1'); break;
    case MUSE_CURR_KEY_2: curr_append_digit(c, '2'); break;
    case MUSE_CURR_KEY_3: curr_append_digit(c, '3'); break;
    case MUSE_CURR_KEY_4: curr_append_digit(c, '4'); break;
    case MUSE_CURR_KEY_5: curr_append_digit(c, '5'); break;
    case MUSE_CURR_KEY_6: curr_append_digit(c, '6'); break;
    case MUSE_CURR_KEY_7: curr_append_digit(c, '7'); break;
    case MUSE_CURR_KEY_8: curr_append_digit(c, '8'); break;
    case MUSE_CURR_KEY_9: curr_append_digit(c, '9'); break;
    }
}

void muse_curr_hold_zero(muse_curr_t *c)
{
    muse_curr_press(c, MUSE_CURR_KEY_DOT);
}

static muse_curr_code_t next_code(muse_curr_code_t code)
{
    return (muse_curr_code_t)(((unsigned)code + 1u) % (unsigned)MUSE_CURR_COUNT);
}

void muse_curr_set_from(muse_curr_t *c, muse_curr_code_t code)
{
    if (!c || (unsigned)code >= MUSE_CURR_COUNT) return;
    if (code == c->to) {
        c->to = c->from;
    }
    c->from = code;
}

void muse_curr_set_to(muse_curr_t *c, muse_curr_code_t code)
{
    if (!c || (unsigned)code >= MUSE_CURR_COUNT) return;
    if (code == c->from) {
        c->from = c->to;
    }
    c->to = code;
}

void muse_curr_cycle_from(muse_curr_t *c)
{
    if (!c) return;
    muse_curr_set_from(c, next_code(c->from));
}

void muse_curr_cycle_to(muse_curr_t *c)
{
    if (!c) return;
    muse_curr_set_to(c, next_code(c->to));
}

void muse_curr_swap(muse_curr_t *c)
{
    if (!c) return;
    muse_curr_code_t tmp = c->from;
    c->from = c->to;
    c->to = tmp;
}

int muse_curr_converted_decimals(double v)
{
    if (!isfinite(v) || v == 0.0 || fabs(v) >= 1000.0) {
        return 0;
    }
    return 2;
}

double muse_curr_parse_amount(const char *s)
{
    if (!s || !s[0] || strcmp(s, ".") == 0) {
        return 0.0;
    }
    char *end = NULL;
    double v = strtod(s, &end);
    if (!isfinite(v) || v < 0.0) {
        return 0.0;
    }
    return v;
}

static bool pivot_value(const muse_curr_rates_t *r, muse_curr_code_t code, double *out)
{
    if (code == MUSE_CURR_THB) {
        *out = 1.0;
        return true;
    }
    if (!r || !r->valid) {
        return false;
    }
    if (code == MUSE_CURR_INR) {
        if (r->inr_per_thb_e6 <= 0) return false;
        *out = (double)r->inr_per_thb_e6 / (double)MUSE_CURR_RATE_SCALE;
        return true;
    }
    if (code == MUSE_CURR_USD) {
        if (r->usd_per_thb_e6 <= 0) return false;
        *out = (double)r->usd_per_thb_e6 / (double)MUSE_CURR_RATE_SCALE;
        return true;
    }
    return false;
}

bool muse_curr_pair_rate(const muse_curr_rates_t *r, muse_curr_code_t from,
                         muse_curr_code_t to, double *rate_out)
{
    if (!rate_out) {
        return false;
    }
    if (from == to) {
        *rate_out = 1.0;
        return true;
    }
    double p_from = 0.0, p_to = 0.0;
    if (!pivot_value(r, from, &p_from) || !pivot_value(r, to, &p_to) || p_from <= 0.0) {
        return false;
    }
    double rate = p_to / p_from;
    if (!isfinite(rate) || rate <= 0.0) {
        return false;
    }
    *rate_out = rate;
    return true;
}

bool muse_curr_convert(const muse_curr_t *c, const muse_curr_rates_t *r, double *out)
{
    if (!c || !out) {
        return false;
    }
    double rate = 0.0;
    if (!muse_curr_pair_rate(r, c->from, c->to, &rate)) {
        return false;
    }
    double v = muse_curr_parse_amount(c->amount) * rate;
    if (!isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}

static void insert_commas_int(const char *digits, char *out, size_t cap)
{
    size_t len = strlen(digits);
    size_t pos = 0;
    for (size_t i = 0; i < len && pos + 1 < cap; i++) {
        if (i > 0 && (len - i) % 3 == 0 && pos + 1 < cap) {
            out[pos++] = ',';
        }
        out[pos++] = digits[i];
    }
    out[pos] = '\0';
}

void muse_curr_format_money(double v, int decimals, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    if (!isfinite(v)) {
        snprintf(out, cap, "--");
        return;
    }
    if (decimals < 0) decimals = 0;
    if (decimals > 6) decimals = 6;
    if (v == 0.0) v = 0.0;

    bool neg = v < 0.0;
    double av = fabs(v);
    char raw[48];
    if (av >= 1e15) {
        snprintf(out, cap, "%.4e", v);
        return;
    }
    snprintf(raw, sizeof(raw), "%.*f", decimals, av);
    char *dot = strchr(raw, '.');
    char frac[16] = "";
    if (dot) {
        snprintf(frac, sizeof(frac), "%s", dot);
        *dot = '\0';
    }
    char grouped[48];
    insert_commas_int(raw, grouped, sizeof(grouped));
    snprintf(out, cap, "%s%s%s", neg ? "-" : "", grouped, frac);
}

void muse_curr_format_entry(const char *raw, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    if (!raw || !raw[0]) {
        snprintf(out, cap, "0");
        return;
    }
    char int_part[MUSE_CURR_AMOUNT_CAP];
    const char *dot = strchr(raw, '.');
    size_t int_len = dot ? (size_t)(dot - raw) : strlen(raw);
    if (int_len == 0) {
        snprintf(int_part, sizeof(int_part), "0");
    } else {
        if (int_len >= sizeof(int_part)) int_len = sizeof(int_part) - 1;
        memcpy(int_part, raw, int_len);
        int_part[int_len] = '\0';
    }
    char grouped[MUSE_CURR_AMOUNT_CAP + 8];
    insert_commas_int(int_part, grouped, sizeof(grouped));
    snprintf(out, cap, "%s%s", grouped, dot ? dot : "");
}

bool muse_curr_format_rate_line(const muse_curr_rates_t *r, muse_curr_code_t from,
                                muse_curr_code_t to, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return false;
    }
    double rate = 0.0;
    if (!muse_curr_pair_rate(r, from, to, &rate)) {
        out[0] = '\0';
        return false;
    }
    if (from == to) {
        snprintf(out, cap, "1 %s = 1 %s", muse_curr_code_name(from), muse_curr_code_name(to));
        return true;
    }
    char rbuf[24];
    int dec = (rate >= 100.0) ? 2 : (rate >= 1.0 ? 4 : 5);
    snprintf(rbuf, sizeof(rbuf), "%.*f", dec, rate);
    trim_trailing_zeros(rbuf, sizeof(rbuf));
    snprintf(out, cap, "1 %s = %s %s", muse_curr_code_name(from), rbuf, muse_curr_code_name(to));
    return true;
}

/* ---------- Strict bounded Frankfurter JSON parser ---------- */

static void skip_ws(const char **p, const char *end)
{
    while (*p < end && (**p == ' ' || **p == '\t' || **p == '\r' || **p == '\n')) {
        (*p)++;
    }
}

static bool parse_json_string(const char **p, const char *end, char *out, size_t cap)
{
    skip_ws(p, end);
    if (*p >= end || **p != '"') {
        return false;
    }
    (*p)++;
    size_t n = 0;
    while (*p < end && **p != '"') {
        if ((unsigned char)**p < 0x20 || **p == '\\') {
            return false;
        }
        if (out && n + 1 < cap) {
            out[n] = **p;
        }
        n++;
        (*p)++;
    }
    if (*p >= end || **p != '"') {
        return false;
    }
    (*p)++;
    if (out) {
        if (n >= cap) return false;
        out[n] = '\0';
    }
    return true;
}

static bool parse_json_number_e6(const char **p, const char *end, int64_t *out)
{
    skip_ws(p, end);
    const char *start = *p;
    if (start >= end || !(isdigit((unsigned char)*start) || *start == '-')) {
        return false;
    }
    char numbuf[32];
    size_t n = 0;
    while (*p < end && (isdigit((unsigned char)**p) || **p == '.' || **p == '-' ||
                        **p == '+' || **p == 'e' || **p == 'E')) {
        if (n + 1 >= sizeof(numbuf)) {
            return false;
        }
        numbuf[n++] = **p;
        (*p)++;
    }
    if (n == 0) {
        return false;
    }
    numbuf[n] = '\0';
    errno = 0;
    char *num_end = NULL;
    double v = strtod(numbuf, &num_end);
    if (errno != 0 || !num_end || *num_end != '\0' || !isfinite(v) || v <= 0.0 || v > 1e9) {
        return false;
    }
    double scaled = v * (double)MUSE_CURR_RATE_SCALE;
    if (!isfinite(scaled) || scaled < 1.0 || scaled > (double)INT64_MAX / 2.0) {
        return false;
    }
    *out = (int64_t)llround(scaled);
    return *out > 0;
}

static bool skip_json_value(const char **p, const char *end, int depth)
{
    if (depth > 4) return false;
    skip_ws(p, end);
    if (*p >= end) return false;
    if (**p == '"') {
        char scratch[64];
        return parse_json_string(p, end, scratch, sizeof(scratch));
    }
    if (**p == '{') {
        (*p)++;
        skip_ws(p, end);
        if (*p < end && **p == '}') { (*p)++; return true; }
        for (;;) {
            if (!parse_json_string(p, end, NULL, 0)) return false;
            skip_ws(p, end);
            if (*p >= end || **p != ':') return false;
            (*p)++;
            if (!skip_json_value(p, end, depth + 1)) return false;
            skip_ws(p, end);
            if (*p >= end) return false;
            if (**p == ',') { (*p)++; continue; }
            if (**p == '}') { (*p)++; return true; }
            return false;
        }
    }
    if (**p == '[') {
        (*p)++;
        skip_ws(p, end);
        if (*p < end && **p == ']') { (*p)++; return true; }
        for (;;) {
            if (!skip_json_value(p, end, depth + 1)) return false;
            skip_ws(p, end);
            if (*p >= end) return false;
            if (**p == ',') { (*p)++; continue; }
            if (**p == ']') { (*p)++; return true; }
            return false;
        }
    }
    const char *start = *p;
    while (*p < end && **p != ',' && **p != '}' && **p != ']' &&
           **p != ' ' && **p != '\t' && **p != '\r' && **p != '\n') {
        (*p)++;
    }
    return *p > start;
}

static bool valid_iso_date(const char *s)
{
    if (strlen(s) != 10) return false;
    for (int i = 0; i < 10; i++) {
        if (i == 4 || i == 7) {
            if (s[i] != '-') return false;
        } else if (!isdigit((unsigned char)s[i])) {
            return false;
        }
    }
    int year = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    int mon = (s[5] - '0') * 10 + (s[6] - '0');
    int day = (s[8] - '0') * 10 + (s[9] - '0');
    return year >= 2000 && year <= 2100 && mon >= 1 && mon <= 12 && day >= 1 && day <= 31;
}

bool muse_curr_parse_frankfurter(const char *json, size_t len, int64_t now_epoch,
                                 muse_curr_rates_t *out, char *err, size_t err_cap)
{
    if (!json || len == 0 || len > MUSE_CURR_JSON_MAX || !out) {
        if (err && err_cap) snprintf(err, err_cap, "Bad response size");
        return false;
    }
    muse_curr_rates_t parsed;
    memset(&parsed, 0, sizeof(parsed));
    bool got_base = false, got_date = false, got_inr = false, got_usd = false;

    const char *p = json;
    const char *end = json + len;
    skip_ws(&p, end);
    if (p >= end || *p != '{') {
        if (err && err_cap) snprintf(err, err_cap, "Invalid JSON");
        return false;
    }
    p++;
    skip_ws(&p, end);
    if (p >= end || *p == '}') {
        if (err && err_cap) snprintf(err, err_cap, "Empty JSON");
        return false;
    }
    for (;;) {
        char key[24];
        if (!parse_json_string(&p, end, key, sizeof(key))) {
            if (err && err_cap) snprintf(err, err_cap, "Malformed key");
            return false;
        }
        skip_ws(&p, end);
        if (p >= end || *p != ':') {
            if (err && err_cap) snprintf(err, err_cap, "Malformed JSON");
            return false;
        }
        p++;
        if (strcmp(key, "base") == 0) {
            char base[16];
            if (!parse_json_string(&p, end, base, sizeof(base)) || strcmp(base, "THB") != 0) {
                if (err && err_cap) snprintf(err, err_cap, "Unexpected base");
                return false;
            }
            got_base = true;
        } else if (strcmp(key, "date") == 0) {
            if (!parse_json_string(&p, end, parsed.date, sizeof(parsed.date)) ||
                !valid_iso_date(parsed.date)) {
                if (err && err_cap) snprintf(err, err_cap, "Invalid date");
                return false;
            }
            got_date = true;
        } else if (strcmp(key, "rates") == 0) {
            skip_ws(&p, end);
            if (p >= end || *p != '{') {
                if (err && err_cap) snprintf(err, err_cap, "Invalid rates object");
                return false;
            }
            p++;
            skip_ws(&p, end);
            if (p >= end || *p == '}') {
                if (err && err_cap) snprintf(err, err_cap, "Empty rates");
                return false;
            }
            for (;;) {
                char rkey[16];
                if (!parse_json_string(&p, end, rkey, sizeof(rkey))) {
                    if (err && err_cap) snprintf(err, err_cap, "Malformed rate key");
                    return false;
                }
                skip_ws(&p, end);
                if (p >= end || *p != ':') {
                    if (err && err_cap) snprintf(err, err_cap, "Malformed rate");
                    return false;
                }
                p++;
                if (strcmp(rkey, "INR") == 0) {
                    if (!parse_json_number_e6(&p, end, &parsed.inr_per_thb_e6)) {
                        if (err && err_cap) snprintf(err, err_cap, "Bad INR rate");
                        return false;
                    }
                    got_inr = true;
                } else if (strcmp(rkey, "USD") == 0) {
                    if (!parse_json_number_e6(&p, end, &parsed.usd_per_thb_e6)) {
                        if (err && err_cap) snprintf(err, err_cap, "Bad USD rate");
                        return false;
                    }
                    got_usd = true;
                } else {
                    if (!skip_json_value(&p, end, 1)) {
                        if (err && err_cap) snprintf(err, err_cap, "Bad rate value");
                        return false;
                    }
                }
                skip_ws(&p, end);
                if (p >= end) {
                    if (err && err_cap) snprintf(err, err_cap, "Truncated rates");
                    return false;
                }
                if (*p == ',') { p++; continue; }
                if (*p == '}') { p++; break; }
                if (err && err_cap) snprintf(err, err_cap, "Malformed rates");
                return false;
            }
        } else {
            if (!skip_json_value(&p, end, 1)) {
                if (err && err_cap) snprintf(err, err_cap, "Malformed field");
                return false;
            }
        }
        skip_ws(&p, end);
        if (p >= end) {
            if (err && err_cap) snprintf(err, err_cap, "Truncated JSON");
            return false;
        }
        if (*p == ',') { p++; continue; }
        if (*p == '}') { p++; break; }
        if (err && err_cap) snprintf(err, err_cap, "Malformed JSON");
        return false;
    }
    skip_ws(&p, end);
    if (p != end) {
        if (err && err_cap) snprintf(err, err_cap, "Trailing JSON");
        return false;
    }
    if (!got_base || !got_date || !got_inr || !got_usd) {
        if (err && err_cap) snprintf(err, err_cap, "Missing rate fields");
        return false;
    }
    parsed.fetched_epoch = now_epoch > 0 ? now_epoch : 0;
    parsed.valid = true;
    *out = parsed;
    if (err && err_cap) err[0] = '\0';
    return true;
}

bool muse_curr_format_short_date(const char *iso_date, char *out, size_t cap)
{
    static const char *const MONTHS[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    if (!iso_date || !out || cap == 0 || !valid_iso_date(iso_date)) {
        if (out && cap) out[0] = '\0';
        return false;
    }
    int mon = (iso_date[5] - '0') * 10 + (iso_date[6] - '0');
    int day = (iso_date[8] - '0') * 10 + (iso_date[9] - '0');
    if (mon < 1 || mon > 12) {
        out[0] = '\0';
        return false;
    }
    snprintf(out, cap, "%d %s", day, MONTHS[mon - 1]);
    return true;
}

void muse_curr_format_status(const muse_curr_rates_t *r, int64_t now_epoch,
                             bool wifi_connected, bool fetching,
                             const char *fetch_err, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    if (fetching) {
        if (r && r->valid) {
            char short_date[12];
            if (!muse_curr_format_short_date(r->date, short_date, sizeof(short_date))) {
                snprintf(short_date, sizeof(short_date), "%s", r->date);
            }
            snprintf(out, cap, "Updating... (cached %s)", short_date);
        } else {
            snprintf(out, cap, "Updating rates...");
        }
        return;
    }
    if (!r || !r->valid) {
        if (!wifi_connected) {
            snprintf(out, cap, "No rates yet - connect Wi-Fi");
        } else if (fetch_err && fetch_err[0]) {
            snprintf(out, cap, "Rate fetch failed: %s", fetch_err);
        } else {
            snprintf(out, cap, "No rates yet - tap refresh");
        }
        return;
    }
    char short_date[12];
    if (!muse_curr_format_short_date(r->date, short_date, sizeof(short_date))) {
        snprintf(short_date, sizeof(short_date), "%s", r->date);
    }
    bool have_age = (now_epoch > 0 && r->fetched_epoch > 0 && now_epoch >= r->fetched_epoch);
    if (!wifi_connected) {
        snprintf(out, cap, "Rates %s | offline, cached", short_date);
        return;
    }
    if (fetch_err && fetch_err[0]) {
        snprintf(out, cap, "Rates %s | cached (%s)", short_date, fetch_err);
        return;
    }
    if (!have_age) {
        snprintf(out, cap, "Rates %s", short_date);
        return;
    }
    int64_t age_s = now_epoch - r->fetched_epoch;
    char age[24];
    if (age_s < 60) {
        snprintf(age, sizeof(age), "just now");
    } else if (age_s < 3600) {
        snprintf(age, sizeof(age), "%dm ago", (int)(age_s / 60));
    } else if (age_s < 86400) {
        snprintf(age, sizeof(age), "%dh ago", (int)(age_s / 3600));
    } else {
        snprintf(age, sizeof(age), "%dd ago", (int)(age_s / 86400));
    }
    snprintf(out, cap, "Rates %s | updated %s", short_date, age);
}

bool muse_curr_format_footer(const muse_curr_rates_t *r, muse_curr_code_t from,
                             muse_curr_code_t to, int64_t now_epoch,
                             bool wifi_connected, bool fetching,
                             const char *fetch_err,
                             char *line1, size_t line1_cap,
                             char *line2, size_t line2_cap)
{
    if (!line1 || line1_cap == 0 || !line2 || line2_cap == 0) {
        return false;
    }
    line1[0] = '\0';
    line2[0] = '\0';

    char rate_buf[48];
    bool have_rate = muse_curr_format_rate_line(r, from, to, rate_buf, sizeof(rate_buf));
    if (!have_rate) {
        snprintf(line1, line1_cap, "No rate loaded");
        if (fetching) {
            snprintf(line2, line2_cap, "Updating rates...");
        } else if (!wifi_connected) {
            snprintf(line2, line2_cap, "No rates yet - connect Wi-Fi");
        } else if (fetch_err && fetch_err[0]) {
            snprintf(line2, line2_cap, "Fetch failed: %s", fetch_err);
        } else {
            snprintf(line2, line2_cap, "Tap footer to refresh");
        }
        return false;
    }

    char short_date[12] = "";
    if (r && r->valid) {
        if (!muse_curr_format_short_date(r->date, short_date, sizeof(short_date))) {
            snprintf(short_date, sizeof(short_date), "%s", r->date);
        }
    }
    if (short_date[0]) {
        /* U+2022 bullet (present in LVGL Montserrat 12/14/16) */
        snprintf(line1, line1_cap, "%s \xE2\x80\xA2 %s", rate_buf, short_date);
    } else {
        snprintf(line1, line1_cap, "%s", rate_buf);
    }

    if (fetching) {
        snprintf(line2, line2_cap, "Updating...");
        return true;
    }
    if (!wifi_connected) {
        snprintf(line2, line2_cap, "offline, cached");
        return true;
    }
    if (fetch_err && fetch_err[0]) {
        snprintf(line2, line2_cap, "cached (%s)", fetch_err);
        return true;
    }
    bool have_age = (r && r->valid && now_epoch > 0 && r->fetched_epoch > 0 &&
                     now_epoch >= r->fetched_epoch);
    if (!have_age) {
        line2[0] = '\0';
        return true;
    }
    int64_t age_s = now_epoch - r->fetched_epoch;
    if (age_s < 60) {
        snprintf(line2, line2_cap, "updated just now");
    } else if (age_s < 3600) {
        snprintf(line2, line2_cap, "updated %dm ago", (int)(age_s / 60));
    } else if (age_s < 86400) {
        snprintf(line2, line2_cap, "updated %dh ago", (int)(age_s / 3600));
    } else {
        snprintf(line2, line2_cap, "updated %dd ago", (int)(age_s / 86400));
    }
    return true;
}
