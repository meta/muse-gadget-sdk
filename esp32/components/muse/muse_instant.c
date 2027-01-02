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


/* Strict whole-utterance matcher for instant voice actions: see muse_instant.h. */

#include "muse_instant.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define NORM_CAP      256   /* normalised copy, NUL included */
#define UTTER_MAX     200   /* longer speech is never an instant action */
#define MAX_TOKENS    24
#define WORD_MAX      16
#define INT_DIGITS_MAX  9
#define FRAC_DIGITS_MAX 6

typedef enum { TK_NUM, TK_WORD, TK_SYM } tk_kind_t;

typedef struct {
    tk_kind_t kind;
    char sym;           /* TK_SYM */
    double num;         /* TK_NUM */
    const char *w;      /* TK_WORD: into the normalised copy, not terminated */
    uint8_t wlen;
} tok_t;

/* ---------- Normalisation ---------- */

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool is_letter(char c)
{
    return c >= 'a' && c <= 'z';
}

/* Lower-case ASCII, whitespace collapsed, thousands commas dropped ("1,000" ->
 * "1000"), the multiplication, division, minus and apostrophe look-alikes
 * mapped to ASCII, one trailing '.', '?' or '!' removed. Other bytes pass
 * through and fail the tokeniser. */
static bool normalise(const char *in, char *out, size_t cap)
{
    size_t len = 0;
    while (in[len] && len <= UTTER_MAX) {
        len++;
    }
    if (len > UTTER_MAX) {
        return false;
    }
    size_t o = 0;
    bool space = false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        char r = (char)c;
        if (c == 0xC3 && i + 1 < len && (unsigned char)in[i + 1] == 0x97) {
            r = '*';
            i++;
        } else if (c == 0xC3 && i + 1 < len && (unsigned char)in[i + 1] == 0xB7) {
            r = '/';
            i++;
        } else if (c == 0xE2 && i + 2 < len && (unsigned char)in[i + 1] == 0x88 &&
                   (unsigned char)in[i + 2] == 0x92) {
            r = '-';
            i += 2;
        } else if (c == 0xE2 && i + 2 < len && (unsigned char)in[i + 1] == 0x80 &&
                   ((unsigned char)in[i + 2] == 0x98 || (unsigned char)in[i + 2] == 0x99)) {
            r = '\'';
            i += 2;
        }
        if (r == ' ' || r == '\t' || r == '\n' || r == '\r') {
            space = true;
            continue;
        }
        if (r >= 'A' && r <= 'Z') {
            r = (char)(r - 'A' + 'a');
        }
        if (r == ',' && o > 0 && is_digit(out[o - 1]) && i + 4 <= len && is_digit(in[i + 1]) &&
            is_digit(in[i + 2]) && is_digit(in[i + 3]) && (i + 4 == len || !is_digit(in[i + 4]))) {
            continue;   /* a thousands comma */
        }
        if (space && o > 0) {
            if (o + 1 >= cap) return false;
            out[o++] = ' ';
        }
        space = false;
        if (o + 1 >= cap) {
            return false;
        }
        out[o++] = r;
    }
    if (o > 0 && (out[o - 1] == '.' || out[o - 1] == '?' || out[o - 1] == '!')) {
        o--;
    }
    while (o > 0 && out[o - 1] == ' ') {
        o--;
    }
    out[o] = '\0';
    return true;
}

/* At most one leading prefix from a closed list. kind 1: any intent; 2: arithmetic only. */
static const char *strip_prefix(const char *s, int *kind)
{
    static const struct { const char *p; int kind; } PREFIXES[] = {
        { "hey muse,", 1 }, { "muse,", 1 }, { "ok", 1 }, { "please", 1 },
        { "what's", 2 }, { "what is", 2 }, { "calculate", 2 },
    };
    *kind = 0;
    for (size_t i = 0; i < sizeof(PREFIXES) / sizeof(PREFIXES[0]); i++) {
        size_t n = strlen(PREFIXES[i].p);
        if (!strncmp(s, PREFIXES[i].p, n) && (s[n] == ' ' || s[n] == '\0')) {
            *kind = PREFIXES[i].kind;
            s += n;
            if (*s == ' ') s++;
            return s;
        }
    }
    return s;
}

/* ---------- Tokeniser ---------- */

/* Numbers (digits, optional fraction, optional leading minus), lower-case words
 * (hyphens inside a word kept), and the symbols + - * / = % $. Anything else fails. */
static bool tokenise(const char *s, tok_t *t, int *count)
{
    int n = 0;
    while (*s) {
        if (*s == ' ') {
            s++;
            continue;
        }
        if (n >= MAX_TOKENS) {
            return false;
        }
        bool neg = *s == '-' && is_digit(s[1]) && (n == 0 || t[n - 1].kind != TK_NUM);
        if (neg || is_digit(*s)) {
            const char *p = neg ? s + 1 : s;
            double v = 0.0;
            int digits = 0;
            while (is_digit(*p)) {
                if (++digits > INT_DIGITS_MAX) return false;
                v = v * 10.0 + (*p++ - '0');
            }
            if (*p == '.') {
                p++;
                int frac = 0;
                double scale = 1.0;
                if (!is_digit(*p)) return false;
                while (is_digit(*p)) {
                    if (++frac > FRAC_DIGITS_MAX) return false;
                    scale /= 10.0;
                    v += (*p++ - '0') * scale;
                }
            }
            t[n].kind = TK_NUM;
            t[n].num = neg ? -v : v;
            n++;
            s = p;
        } else if (is_letter(*s) || *s == '\'') {
            const char *p = s;
            while (is_letter(*p) || *p == '\'' || (*p == '-' && p > s && is_letter(p[-1]) && is_letter(p[1]))) {
                p++;
            }
            if (p - s >= WORD_MAX) return false;
            t[n].kind = TK_WORD;
            t[n].w = s;
            t[n].wlen = (uint8_t)(p - s);
            n++;
            s = p;
        } else if (strchr("+-*/=%$", *s)) {
            t[n].kind = TK_SYM;
            t[n].sym = *s++;
            n++;
        } else {
            return false;
        }
    }
    *count = n;
    return true;
}

static bool word_is(const tok_t *t, const char *w)
{
    return t->kind == TK_WORD && strlen(w) == t->wlen && !memcmp(t->w, w, t->wlen);
}

static bool sym_is(const tok_t *t, char c)
{
    return t->kind == TK_SYM && t->sym == c;
}

/* Consumes the words of the space-separated literal ("divided by") at *i. */
static bool take_words(const tok_t *t, int n, int *i, const char *lit)
{
    int j = *i;
    while (*lit) {
        const char *sp = strchr(lit, ' ');
        size_t len = sp ? (size_t)(sp - lit) : strlen(lit);
        if (j >= n || t[j].kind != TK_WORD || t[j].wlen != len || memcmp(t[j].w, lit, len)) {
            return false;
        }
        j++;
        lit += len + (sp ? 1 : 0);
    }
    *i = j;
    return true;
}

/* ---------- Number words (0..999,999 and "point" digits) ---------- */

static const char *const UNITS[] = {
    "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
    "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen",
};
static const char *const TENS[] = {
    "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety",
};

static bool span_is(const char *w, size_t len, const char *lit)
{
    return strlen(lit) == len && !memcmp(w, lit, len);
}

static int unit_value(const char *w, size_t len)
{
    for (int i = 0; i < 20; i++) {
        if (span_is(w, len, UNITS[i])) return i;
    }
    return -1;
}

static int tens_value(const char *w, size_t len)
{
    for (int i = 0; i < 8; i++) {
        if (span_is(w, len, TENS[i])) return (i + 2) * 10;
    }
    return -1;
}

/* "twenty-five": a tens word, a hyphen and a unit 1..9. 21..99, or -1. */
static int hyphen_value(const char *w, size_t len)
{
    const char *h = memchr(w, '-', len);
    if (!h) return -1;
    int tens = tens_value(w, (size_t)(h - w));
    int unit = unit_value(h + 1, len - (size_t)(h - w) - 1);
    return (tens > 0 && unit >= 1 && unit <= 9) ? tens + unit : -1;
}

static bool is_number_word(const tok_t *t)
{
    return t->kind == TK_WORD &&
           (unit_value(t->w, t->wlen) >= 0 || tens_value(t->w, t->wlen) > 0 || hyphen_value(t->w, t->wlen) > 0);
}

/* A run of number words at *i, whole: "two hundred and five", "twelve thousand",
 * "three point one four". Any word out of order fails; the first word that is
 * not a number word ends the run. */
static bool parse_number_words(const tok_t *t, int n, int *pos, double *out)
{
    int i = *pos;
    long total = 0, hundreds = 0, sub = 0;
    int sub_state = 0;   /* 0 none, 1 complete unit or teen, 2 tens awaiting a unit */
    bool any = false, zero = false, have_hundred = false, have_thousand = false, scale = false;
    for (; i < n && t[i].kind == TK_WORD; i++) {
        const char *w = t[i].w;
        size_t len = t[i].wlen;
        if (span_is(w, len, "and")) {
            if (!scale || i + 1 >= n || !is_number_word(&t[i + 1])) break;
            scale = false;
            continue;
        }
        int hy = hyphen_value(w, len);
        int u = unit_value(w, len);
        int tv = tens_value(w, len);
        if (hy > 0) {
            if (sub_state != 0) return false;
            sub = hy;
            sub_state = 1;
        } else if (u == 0) {
            if (any) return false;
            zero = true;
        } else if (u >= 1 && u <= 9) {
            if (sub_state == 0) sub = u;
            else if (sub_state == 2) sub += u;
            else return false;
            sub_state = 1;
        } else if (u >= 10) {
            if (sub_state != 0) return false;
            sub = u;
            sub_state = 1;
        } else if (tv > 0) {
            if (sub_state != 0) return false;
            sub = tv;
            sub_state = 2;
        } else if (span_is(w, len, "hundred")) {
            if (have_hundred || sub_state != 1 || sub < 1 || sub > 9 || hundreds) return false;
            hundreds = sub * 100;
            sub = 0;
            sub_state = 0;
            have_hundred = true;
            scale = true;
            any = true;
            continue;
        } else if (span_is(w, len, "thousand")) {
            if (have_thousand || hundreds + sub < 1) return false;
            total = (hundreds + sub) * 1000;
            hundreds = sub = 0;
            sub_state = 0;
            have_hundred = false;
            have_thousand = true;
            scale = true;
            any = true;
            continue;
        } else {
            break;
        }
        scale = false;
        any = true;
        if (zero) {
            i++;
            break;
        }
    }
    if (!any) return false;
    double v = (double)(total + hundreds + sub);
    if (i < n && word_is(&t[i], "point")) {
        int j = i + 1, digits = 0;
        double scale_f = 1.0, frac = 0.0;
        while (j < n && t[j].kind == TK_WORD) {
            int d = unit_value(t[j].w, t[j].wlen);
            if (d < 0 || d > 9) break;
            if (++digits > FRAC_DIGITS_MAX) return false;
            scale_f /= 10.0;
            frac += d * scale_f;
            j++;
        }
        if (digits > 0) {
            v += frac;
            i = j;
        }
    }
    *out = v;
    *pos = i;
    return true;
}

/* A number: digits, or number words. */
static bool parse_num(const tok_t *t, int n, int *i, double *v)
{
    if (*i >= n) return false;
    if (t[*i].kind == TK_NUM) {
        *v = t[*i].num;
        (*i)++;
        return true;
    }
    return parse_number_words(t, n, i, v);
}

/* ---------- Arithmetic ---------- */

static bool parse_op(const tok_t *t, int n, int *i, char *op)
{
    if (*i >= n) return false;
    if (t[*i].kind == TK_SYM) {
        char c = t[*i].sym;
        if (c == '+' || c == '-' || c == '*' || c == '/') {
            *op = c;
            (*i)++;
            return true;
        }
        return false;
    }
    if (take_words(t, n, i, "times") || take_words(t, n, i, "x") || take_words(t, n, i, "multiplied by")) {
        *op = '*';
    } else if (take_words(t, n, i, "plus")) {
        *op = '+';
    } else if (take_words(t, n, i, "minus")) {
        *op = '-';
    } else if (take_words(t, n, i, "divided by") || take_words(t, n, i, "over")) {
        *op = '/';
    } else {
        return false;
    }
    return true;
}

static bool match_calc(const tok_t *t, int n, muse_instant_t *m)
{
    if (n > 0 && (sym_is(&t[n - 1], '=') || word_is(&t[n - 1], "equals") || word_is(&t[n - 1], "equal"))) {
        n--;
    }
    int i = 0;
    double a, b;
    char op;
    if (!parse_num(t, n, &i, &a) || !parse_op(t, n, &i, &op) || !parse_num(t, n, &i, &b) || i != n) {
        return false;
    }
    if (op == '/' && b == 0.0) {
        return false;
    }
    m->kind = MUSE_INSTANT_CALC;
    m->a = a;
    m->b = b;
    m->op = op;
    return true;
}

/* ---------- Currency ---------- */

static bool parse_cur(const tok_t *t, int n, int *i, muse_curr_code_t *code)
{
    static const struct { const char *lit; muse_curr_code_t code; } ALIASES[] = {
        { "thai baht", MUSE_CURR_THB }, { "baht", MUSE_CURR_THB }, { "bhat", MUSE_CURR_THB },
        { "thb", MUSE_CURR_THB },
        { "indian rupees", MUSE_CURR_INR }, { "indian rupee", MUSE_CURR_INR }, { "rupees", MUSE_CURR_INR },
        { "rupee", MUSE_CURR_INR }, { "inr", MUSE_CURR_INR }, { "rs", MUSE_CURR_INR },
        { "us dollars", MUSE_CURR_USD }, { "us dollar", MUSE_CURR_USD }, { "dollars", MUSE_CURR_USD },
        { "dollar", MUSE_CURR_USD }, { "usd", MUSE_CURR_USD }, { "bucks", MUSE_CURR_USD },
    };
    for (size_t k = 0; k < sizeof(ALIASES) / sizeof(ALIASES[0]); k++) {
        if (take_words(t, n, i, ALIASES[k].lit)) {
            *code = ALIASES[k].code;
            return true;
        }
    }
    return false;
}

/* "NUM CUR" or "$NUM". */
static bool parse_amount(const tok_t *t, int n, int *i, double *amount, muse_curr_code_t *code)
{
    if (*i < n && sym_is(&t[*i], '$')) {
        (*i)++;
        *code = MUSE_CURR_USD;
        return parse_num(t, n, i, amount);
    }
    return parse_num(t, n, i, amount) && parse_cur(t, n, i, code);
}

static bool match_fx(const tok_t *t, int n, muse_instant_t *m)
{
    int i = 0;
    bool convert = take_words(t, n, &i, "convert");
    bool how_much = !convert && take_words(t, n, &i, "how much is");
    double amount = 0.0;
    muse_curr_code_t from, to;
    if (!parse_amount(t, n, &i, &amount, &from)) {
        return false;
    }
    bool link;
    if (convert) {
        link = take_words(t, n, &i, "to") || take_words(t, n, &i, "into");
    } else if (how_much) {
        link = take_words(t, n, &i, "in");
    } else {
        link = take_words(t, n, &i, "in") || take_words(t, n, &i, "to") || take_words(t, n, &i, "into");
    }
    if (!link || !parse_cur(t, n, &i, &to) || i != n || from == to || amount < 0.0) {
        return false;
    }
    m->kind = MUSE_INSTANT_FX;
    m->a = amount;
    m->from = from;
    m->to = to;
    return true;
}

/* ---------- Brightness ---------- */

static bool match_bright_words(const tok_t *t, int n, int form, muse_instant_t *m)
{
    int i = 0;
    if (form == 1) {
        take_words(t, n, &i, "set");
        take_words(t, n, &i, "the");
    } else {
        take_words(t, n, &i, "screen");
    }
    if (!take_words(t, n, &i, "brightness")) return false;
    if (form == 1) take_words(t, n, &i, "to");
    double v;
    if (!parse_num(t, n, &i, &v)) return false;
    if (i < n && (sym_is(&t[i], '%') || word_is(&t[i], "percent"))) i++;
    if (i != n || v < 0.0 || v > 100.0) return false;
    m->kind = MUSE_INSTANT_BRIGHT;
    m->a = v;
    m->op = '=';
    return true;
}

static bool match_bright_relative(const char *s, muse_instant_t *m)
{
    static const char *const DIMMER[] = { "dimmer", "make it dimmer", "dim the screen", "lower brightness" };
    static const char *const BRIGHTER[] = { "brighter", "make it brighter", "brighten the screen",
                                            "raise brightness" };
    for (size_t k = 0; k < sizeof(DIMMER) / sizeof(DIMMER[0]); k++) {
        if (!strcmp(s, DIMMER[k]) || !strcmp(s, BRIGHTER[k])) {
            m->kind = MUSE_INSTANT_BRIGHT;
            m->a = MUSE_INSTANT_BRIGHT_STEP;
            m->op = !strcmp(s, DIMMER[k]) ? '-' : '+';
            return true;
        }
    }
    return false;
}

/* ---------- Public API ---------- */

bool muse_instant_match(const char *utterance, muse_instant_t *out)
{
    if (!utterance || !out) {
        return false;
    }
    char norm[NORM_CAP];
    if (!normalise(utterance, norm, sizeof(norm))) {
        return false;
    }
    int prefix;
    const char *rest = strip_prefix(norm, &prefix);
    if (!*rest) {
        return false;
    }
    muse_instant_t m;
    memset(&m, 0, sizeof(m));
    if (prefix != 2 && match_bright_relative(rest, &m)) {
        *out = m;
        return true;
    }
    tok_t t[MAX_TOKENS];
    int n = 0;
    if (!tokenise(rest, t, &n) || n == 0) {
        return false;
    }
    bool ok = (prefix != 2 && (match_bright_words(t, n, 1, &m) || match_bright_words(t, n, 2, &m) ||
                               match_fx(t, n, &m))) ||
              match_calc(t, n, &m);
    if (ok) {
        *out = m;
    }
    return ok;
}

/* Inserts thousands commas into a plain "[-]digits[.digits]" number. */
static bool group_number(const char *num, char *out, size_t cap)
{
    const char *p = num;
    size_t o = 0;
    if (*p == '-') {
        if (cap < 2) return false;
        out[o++] = *p++;
    }
    const char *d = p;
    while (is_digit(*d)) d++;
    if ((*d != '\0' && *d != '.') || d == p) {
        return snprintf(out, cap, "%s", num) < (int)cap;   /* exponent form or the like: as is */
    }
    size_t ints = (size_t)(d - p);
    for (size_t k = 0; k < ints; k++) {
        if (o + 2 >= cap) return false;
        out[o++] = p[k];
        size_t left = ints - k - 1;
        if (left > 0 && left % 3 == 0) out[o++] = ',';
    }
    size_t rest = strlen(d);
    if (o + rest + 1 > cap) return false;
    memcpy(out + o, d, rest + 1);
    return true;
}

static bool format_plain(double v, char *out, size_t cap)
{
    char raw[48];
    muse_calc_format_number(v, raw, sizeof(raw));
    return group_number(raw, out, cap);
}

/* "%.6f" without the zeros: an expression muse_calc_eval_expr reads (never an exponent). */
static void expr_number(double v, char *out, size_t cap)
{
    snprintf(out, cap, "%.6f", v);
    char *end = out + strlen(out);
    while (end > out && end[-1] == '0') *--end = '\0';
    if (end > out && end[-1] == '.') *--end = '\0';
    if (!strcmp(out, "-0")) strcpy(out, "0");
}

static bool format_calc(const muse_instant_t *m, char *out, size_t cap)
{
    char a[24], b[24], expr[MUSE_CALC_EXPR_CAP];
    expr_number(m->a, a, sizeof(a));
    expr_number(m->b, b, sizeof(b));
    if (snprintf(expr, sizeof(expr), "(%s)%c(%s)", a, m->op, b) >= (int)sizeof(expr)) {
        return false;
    }
    double r;
    if (!muse_calc_eval_expr(expr, &r)) {
        return false;
    }
    char sa[32], sb[32], sr[48];
    if (!format_plain(m->a, sa, sizeof(sa)) || !format_plain(m->b, sb, sizeof(sb)) ||
        !format_plain(r, sr, sizeof(sr))) {
        return false;
    }
    return snprintf(out, cap, "%s %c %s = %s", sa, m->op == '*' ? 'x' : m->op, sb, sr) < (int)cap;
}

static bool format_fx(const muse_instant_t *m, const muse_curr_rates_t *rates, int64_t now_epoch, char *out,
                      size_t cap)
{
    double rate;
    if (!rates || !rates->valid || m->from == m->to || !muse_curr_pair_rate(rates, m->from, m->to, &rate)) {
        return false;
    }
    double v = m->a * rate;
    if (!isfinite(v)) {
        return false;
    }
    char amount[32], money[48], status[64];
    if (!format_plain(m->a, amount, sizeof(amount))) {
        return false;
    }
    muse_curr_format_money(v, muse_curr_converted_decimals(v), money, sizeof(money));
    muse_curr_format_status(rates, now_epoch, true, false, NULL, status, sizeof(status));
    return snprintf(out, cap, "%s %s = %s %s\n%s", amount, muse_curr_code_name(m->from), money,
                    muse_curr_code_name(m->to), status) < (int)cap;
}

bool muse_instant_format(const muse_instant_t *m, const muse_curr_rates_t *rates, int64_t now_epoch,
                         char *out, size_t cap)
{
    if (!m || !out || cap == 0) {
        return false;
    }
    out[0] = '\0';
    bool ok = false;
    switch (m->kind) {
    case MUSE_INSTANT_CALC:
        ok = format_calc(m, out, cap);
        break;
    case MUSE_INSTANT_FX:
        ok = format_fx(m, rates, now_epoch, out, cap);
        break;
    case MUSE_INSTANT_BRIGHT:
        ok = m->op == '=' && m->a >= 0.0 && m->a <= 100.0 &&
             snprintf(out, cap, "Brightness %d%%", (int)lround(m->a)) < (int)cap;
        break;
    default:
        break;
    }
    if (!ok) {
        out[0] = '\0';
    }
    return ok;
}

int muse_instant_bright_target(const muse_instant_t *m, int current, int min_pct)
{
    int v = current;
    if (m && m->kind == MUSE_INSTANT_BRIGHT) {
        int a = (int)lround(m->a);
        v = m->op == '=' ? a : m->op == '+' ? current + a : current - a;
    }
    if (min_pct < 0) min_pct = 0;
    if (min_pct > 100) min_pct = 100;
    return v < min_pct ? min_pct : v > 100 ? 100 : v;
}
