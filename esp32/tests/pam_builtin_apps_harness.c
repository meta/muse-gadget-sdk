/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "muse_pam_apps_core.h"

static void assert_near(double got, double want, double eps)
{
    if (fabs(got - want) > eps) {
        fprintf(stderr, "FAIL: got %.10f want %.10f (eps %.10f)\n", got, want, eps);
        assert(0);
    }
}

static void assert_box_in_circle(const char *name, int x, int y, int w, int h, double min_margin)
{
    const double cx = MUSE_PAM_APP_CENTER_X;
    const double cy = MUSE_PAM_APP_CENTER_Y;
    const double r = MUSE_PAM_APP_RADIUS;
    const int xs[2] = { x, x + w };
    const int ys[2] = { y, y + h };
    double max_d = 0.0;
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            double d = hypot((double)xs[i] - cx, (double)ys[j] - cy);
            if (d > max_d) max_d = d;
        }
    }
    double margin = r - max_d;
    if (margin < min_margin) {
        fprintf(stderr, "FAIL circle check %s: (%d,%d %dx%d) margin=%.2f < %.2f\n",
                name, x, y, w, h, margin, min_margin);
        assert(0);
    }
}

static void test_geometry_and_gestures(void)
{
    /* Apps menu (unchanged). */
    assert_box_in_circle("apps.title", MUSE_PAM_APPS_TITLE_X, MUSE_PAM_APPS_TITLE_Y,
                         MUSE_PAM_APPS_TITLE_W, MUSE_PAM_APPS_TITLE_H, 10.0);
    assert_box_in_circle("apps.card0", MUSE_PAM_APPS_CARD_X, MUSE_PAM_APPS_CARD0_Y,
                         MUSE_PAM_APPS_CARD_W, MUSE_PAM_APPS_CARD_H, 10.0);
    assert_box_in_circle("apps.card1", MUSE_PAM_APPS_CARD_X, MUSE_PAM_APPS_CARD1_Y,
                         MUSE_PAM_APPS_CARD_W, MUSE_PAM_APPS_CARD_H, 10.0);

    /* Calculator edge-to-edge: 4x4 exact quarters + 1x3 exact thirds + full-bleed '=' teal dome. */
    assert(MUSE_PAM_CALC_KEYPAD_X == 0);
    assert(MUSE_PAM_CALC_KEYPAD_W == MUSE_PAM_APP_SCREEN_W);
    assert(MUSE_PAM_CALC_KEY_COLS * MUSE_PAM_CALC_KEY_W +
           (MUSE_PAM_CALC_KEY_COLS - 1) * MUSE_PAM_CALC_KEY_GAP_X == MUSE_PAM_APP_SCREEN_W);
    assert(MUSE_PAM_CALC_ROW4_COLS * MUSE_PAM_CALC_ROW4_KEY_W +
           (MUSE_PAM_CALC_ROW4_COLS - 1) * MUSE_PAM_CALC_ROW4_GAP_X == MUSE_PAM_APP_SCREEN_W);
    assert(MUSE_PAM_CALC_ROW4_Y == MUSE_PAM_CALC_KEYPAD_Y + MUSE_PAM_CALC_TOP4_H + MUSE_PAM_CALC_KEY_GAP_Y);
    assert(MUSE_PAM_CALC_EQ_Y == MUSE_PAM_CALC_ROW4_Y + MUSE_PAM_CALC_KEY_H + MUSE_PAM_CALC_KEY_GAP_Y);
    assert(MUSE_PAM_CALC_EQ_Y + MUSE_PAM_CALC_EQ_H == MUSE_PAM_APP_SCREEN_H);
    assert_box_in_circle("calc.expr", MUSE_PAM_CALC_EXPR_X, MUSE_PAM_CALC_EXPR_Y,
                         MUSE_PAM_CALC_EXPR_W, MUSE_PAM_CALC_EXPR_H, 10.0);
    assert_box_in_circle("calc.disp", MUSE_PAM_CALC_DISP_X, MUSE_PAM_CALC_DISP_Y,
                         MUSE_PAM_CALC_DISP_W, MUSE_PAM_CALC_DISP_H, 10.0);
    assert(MUSE_PAM_CALC_EXPR_X == MUSE_PAM_APP_SCREEN_W - (MUSE_PAM_CALC_EXPR_X + MUSE_PAM_CALC_EXPR_W));
    assert(MUSE_PAM_CALC_DISP_X == MUSE_PAM_APP_SCREEN_W - (MUSE_PAM_CALC_DISP_X + MUSE_PAM_CALC_DISP_W));
    /* Expression and result flush right. */
    assert(MUSE_PAM_CALC_EXPR_X + MUSE_PAM_CALC_EXPR_W == MUSE_PAM_CALC_DISP_X + MUSE_PAM_CALC_DISP_W);
    assert(MUSE_PAM_CALC_DISP_Y + MUSE_PAM_CALC_DISP_H < MUSE_PAM_CALC_KEYPAD_Y);
    /* Outer bottom row label centers (., backspace) after inset sit well inside the round display. */
    int calc_row4_cy = MUSE_PAM_CALC_ROW4_Y + MUSE_PAM_CALC_KEY_H / 2;
    int calc_left_lbl_cx = MUSE_PAM_CALC_ROW4_KEY_W / 2 + MUSE_PAM_CALC_EDGE_INSET_X;
    int calc_right_lbl_cx = MUSE_PAM_APP_SCREEN_W - calc_left_lbl_cx;
    assert_box_in_circle("calc.row4_left_lbl", calc_left_lbl_cx - 10, calc_row4_cy - 10, 20, 20, 15.0);
    assert_box_in_circle("calc.row4_right_lbl", calc_right_lbl_cx - 10, calc_row4_cy - 10, 20, 20, 15.0);

    /* Currency edge-to-edge 3x4 + symmetric pills/amounts/swap + footer gap. */
    assert(MUSE_PAM_CURR_KEYPAD_X == 0);
    assert(MUSE_PAM_CURR_KEYPAD_W == MUSE_PAM_APP_SCREEN_W);
    assert(MUSE_PAM_CURR_KEY_COLS * MUSE_PAM_CURR_KEY_W +
           (MUSE_PAM_CURR_KEY_COLS - 1) * MUSE_PAM_CURR_KEY_GAP_X == MUSE_PAM_APP_SCREEN_W);
    assert_box_in_circle("curr.from_pill", MUSE_PAM_CURR_FROM_PILL_X, MUSE_PAM_CURR_PILL_Y,
                         MUSE_PAM_CURR_PILL_W, MUSE_PAM_CURR_PILL_H, 10.0);
    assert_box_in_circle("curr.to_pill", MUSE_PAM_CURR_TO_PILL_X, MUSE_PAM_CURR_PILL_Y,
                         MUSE_PAM_CURR_PILL_W, MUSE_PAM_CURR_PILL_H, 10.0);
    assert(MUSE_PAM_CURR_FROM_PILL_X ==
           MUSE_PAM_APP_SCREEN_W - (MUSE_PAM_CURR_TO_PILL_X + MUSE_PAM_CURR_PILL_W));
    assert_box_in_circle("curr.from_amt", MUSE_PAM_CURR_FROM_AMT_X, MUSE_PAM_CURR_AMT_Y,
                         MUSE_PAM_CURR_AMT_W, MUSE_PAM_CURR_AMT_H, 10.0);
    assert_box_in_circle("curr.to_amt", MUSE_PAM_CURR_TO_AMT_X, MUSE_PAM_CURR_AMT_Y,
                         MUSE_PAM_CURR_AMT_W, MUSE_PAM_CURR_AMT_H, 10.0);
    assert_box_in_circle("curr.swap", MUSE_PAM_CURR_SWAP_X, MUSE_PAM_CURR_SWAP_Y,
                         MUSE_PAM_CURR_SWAP_SIZE, MUSE_PAM_CURR_SWAP_SIZE, 10.0);
    assert(MUSE_PAM_CURR_FROM_AMT_X == MUSE_PAM_CURR_FROM_PILL_X);
    assert(MUSE_PAM_CURR_TO_AMT_X + MUSE_PAM_CURR_AMT_W ==
           MUSE_PAM_CURR_TO_PILL_X + MUSE_PAM_CURR_PILL_W);
    assert(MUSE_PAM_CURR_SWAP_X - (MUSE_PAM_CURR_FROM_AMT_X + MUSE_PAM_CURR_AMT_W) ==
           MUSE_PAM_CURR_TO_AMT_X - (MUSE_PAM_CURR_SWAP_X + MUSE_PAM_CURR_SWAP_SIZE));
    assert(MUSE_PAM_CURR_SWAP_Y + MUSE_PAM_CURR_SWAP_SIZE / 2 ==
           MUSE_PAM_CURR_AMT_Y + MUSE_PAM_CURR_AMT_H / 2);
    assert(MUSE_PAM_CURR_AMT_Y + MUSE_PAM_CURR_AMT_H < MUSE_PAM_CURR_KEYPAD_Y);

    /* Outer bottom label centers (C, backspace) inside round display. */
    int curr_row3_cy = MUSE_PAM_CURR_KEYPAD_Y +
                       3 * (MUSE_PAM_CURR_KEY_H + MUSE_PAM_CURR_KEY_GAP_Y) +
                       MUSE_PAM_CURR_KEY_H / 2;
    int curr_left_lbl_cx = MUSE_PAM_CURR_KEY_W / 2 + MUSE_PAM_CURR_EDGE_INSET_X;
    int curr_right_lbl_cx = MUSE_PAM_APP_SCREEN_W - curr_left_lbl_cx;
    assert_box_in_circle("curr.row3_left_lbl", curr_left_lbl_cx - 10, curr_row3_cy - 10, 20, 20, 15.0);
    assert_box_in_circle("curr.row3_right_lbl", curr_right_lbl_cx - 10, curr_row3_cy - 10, 20, 20, 15.0);

    /* Footer separated cleanly below keypad and inside circle. */
    assert(MUSE_PAM_CURR_RATE_Y - (MUSE_PAM_CURR_KEYPAD_Y + MUSE_PAM_CURR_KEYPAD_H) >= 10);
    assert_box_in_circle("curr.rate", MUSE_PAM_CURR_RATE_X, MUSE_PAM_CURR_RATE_Y,
                         MUSE_PAM_CURR_RATE_W, MUSE_PAM_CURR_RATE_H, 10.0);
    assert_box_in_circle("curr.date", MUSE_PAM_CURR_DATE_X, MUSE_PAM_CURR_DATE_Y,
                         MUSE_PAM_CURR_DATE_W, MUSE_PAM_CURR_DATE_H, 10.0);
    assert(MUSE_PAM_CURR_RATE_X ==
           MUSE_PAM_APP_SCREEN_W - (MUSE_PAM_CURR_RATE_X + MUSE_PAM_CURR_RATE_W));
    assert(MUSE_PAM_CURR_DATE_X ==
           MUSE_PAM_APP_SCREEN_W - (MUSE_PAM_CURR_DATE_X + MUSE_PAM_CURR_DATE_W));

    /* Gesture routing: swipe-right always navigates back (no rollers remain). */
    assert(muse_pam_apps_gesture_back_allowed(true));
    assert(!muse_pam_apps_gesture_back_allowed(false));
}

static void press_seq(muse_calc_t *c, const char *seq)
{
    for (const char *p = seq; *p; p++) {
        switch (*p) {
        case '0': muse_calc_press(c, MUSE_CALC_KEY_0); break;
        case '1': muse_calc_press(c, MUSE_CALC_KEY_1); break;
        case '2': muse_calc_press(c, MUSE_CALC_KEY_2); break;
        case '3': muse_calc_press(c, MUSE_CALC_KEY_3); break;
        case '4': muse_calc_press(c, MUSE_CALC_KEY_4); break;
        case '5': muse_calc_press(c, MUSE_CALC_KEY_5); break;
        case '6': muse_calc_press(c, MUSE_CALC_KEY_6); break;
        case '7': muse_calc_press(c, MUSE_CALC_KEY_7); break;
        case '8': muse_calc_press(c, MUSE_CALC_KEY_8); break;
        case '9': muse_calc_press(c, MUSE_CALC_KEY_9); break;
        case '.': muse_calc_press(c, MUSE_CALC_KEY_DOT); break;
        case '(': muse_calc_press(c, MUSE_CALC_KEY_LPAREN); break;
        case ')': muse_calc_press(c, MUSE_CALC_KEY_RPAREN); break;
        case '+': muse_calc_press(c, MUSE_CALC_KEY_ADD); break;
        case '-': muse_calc_press(c, MUSE_CALC_KEY_SUB); break;
        case 'x': muse_calc_press(c, MUSE_CALC_KEY_MUL); break;
        case '/': muse_calc_press(c, MUSE_CALC_KEY_DIV); break;
        case '=': muse_calc_press(c, MUSE_CALC_KEY_EQ); break;
        case 'b': muse_calc_press(c, MUSE_CALC_KEY_BACKSPACE); break;
        case 'C': muse_calc_press(c, MUSE_CALC_KEY_CLEAR); break;
        default: assert(0);
        }
    }
}

static void test_calculator_expressions(void)
{
    double v = 0.0;

    /* Operator precedence */
    assert(muse_calc_eval_expr("2+3x4", &v));     assert_near(v, 14.0, 1e-12);
    assert(muse_calc_eval_expr("10-6/2", &v));    assert_near(v, 7.0, 1e-12);
    assert(muse_calc_eval_expr("2+3*4-5", &v));   assert_near(v, 9.0, 1e-12);

    /* Brackets & nesting */
    assert(muse_calc_eval_expr("(2+3)x4", &v));           assert_near(v, 20.0, 1e-12);
    assert(muse_calc_eval_expr("2x(3+(4x5))", &v));       assert_near(v, 46.0, 1e-12);
    assert(muse_calc_eval_expr("((1+2)x(3+4))/7", &v));   assert_near(v, 3.0, 1e-12);

    /* Implicit multiplication */
    assert(muse_calc_eval_expr("2(3+4)", &v));    assert_near(v, 14.0, 1e-12);
    assert(muse_calc_eval_expr("(1+2)(3)", &v));  assert_near(v, 9.0, 1e-12);
    assert(muse_calc_eval_expr("(2+3)4", &v));    assert_near(v, 20.0, 1e-12);
    assert(muse_calc_eval_expr("2((3))", &v));    assert_near(v, 6.0, 1e-12);
    assert(muse_calc_eval_expr("-2(3+4)", &v));   assert_near(v, -14.0, 1e-12);

    /* Unary minus & plus */
    assert(muse_calc_eval_expr("-(3+2)", &v));    assert_near(v, -5.0, 1e-12);
    assert(muse_calc_eval_expr("5x-2", &v));      assert_near(v, -10.0, 1e-12);
    assert(muse_calc_eval_expr("-3+5", &v));      assert_near(v, 2.0, 1e-12);
    assert(muse_calc_eval_expr("+7", &v));        assert_near(v, 7.0, 1e-12);
    assert(muse_calc_eval_expr("2+-3", &v));      assert_near(v, -1.0, 1e-12);

    /* Decimals */
    assert(muse_calc_eval_expr("0.1+0.2", &v));   assert_near(v, 0.3, 1e-12);
    assert(muse_calc_eval_expr(".5+.5", &v));     assert_near(v, 1.0, 1e-12);

    /* Invalid expressions must return false (Error) cleanly. */
    const char *bad[] = {
        "",
        "()",
        "(2+3",
        "2+3)",
        "2+",
        "2x",
        "2/",
        "2+x3",
        "1.2.3",
        ".",
        "9/0",
        "5/(3-3)",
        "1e99x1e99",
        /* 17 levels deep > MUSE_CALC_MAX_DEPTH (16) */
        "(((((((((((((((((1)))))))))))))))))",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        if (muse_calc_eval_expr(bad[i], &v)) {
            fprintf(stderr, "FAIL: expected error for '%s', got %g\n", bad[i], v);
            assert(0);
        }
    }

    /* Interactive state machine */
    muse_calc_t c;
    muse_calc_init(&c);
    assert(strcmp(muse_calc_display(&c), "0") == 0);
    assert(strcmp(muse_calc_expr_line(&c), "") == 0);

    /* Typing expression updates both lines cleanly. */
    press_seq(&c, "(2+3)x4");
    assert(strcmp(muse_calc_expr_line(&c), "(2+3)x4") == 0);
    assert(strcmp(muse_calc_display(&c), "(2+3)x4") == 0);

    /* '=' evaluates. */
    press_seq(&c, "=");
    assert(strcmp(muse_calc_expr_line(&c), "(2+3)x4 =") == 0);
    assert(strcmp(muse_calc_display(&c), "20") == 0);

    /* After '=', operator continues from result. */
    press_seq(&c, "+5=");
    assert(strcmp(muse_calc_expr_line(&c), "20+5 =") == 0);
    assert(strcmp(muse_calc_display(&c), "25") == 0);

    /* After '=', digit starts fresh expression. */
    press_seq(&c, "7");
    assert(strcmp(muse_calc_expr_line(&c), "7") == 0);
    assert(strcmp(muse_calc_display(&c), "7") == 0);

    /* After '=', '(' starts fresh expression. */
    press_seq(&c, "=(3+2)x2=");
    assert(strcmp(muse_calc_display(&c), "10") == 0);

    /* Precedence & implicit multiplication after '='. */
    press_seq(&c, "C2+3x4=");
    assert(strcmp(muse_calc_display(&c), "14") == 0);
    press_seq(&c, "(1+2)(3)=");
    assert(strcmp(muse_calc_display(&c), "9") == 0);

    /* Decimal formatting: 0.1+0.2 -> 0.3 */
    press_seq(&c, "C0.1+0.2=");
    assert(strcmp(muse_calc_display(&c), "0.3") == 0);

    /* Duplicate dot ignored inside same number token. */
    press_seq(&c, "C1.2.3");
    assert(strcmp(muse_calc_display(&c), "1.23") == 0);

    /* Backspace edits expression text (even right after '='). */
    press_seq(&c, "C2+3x4=");
    assert(strcmp(muse_calc_display(&c), "14") == 0);
    press_seq(&c, "b5=");
    assert(strcmp(muse_calc_display(&c), "17") == 0); /* 2+3x5 = 17 */

    /* Div-by-zero & unbalanced Error + recovery on next digit. */
    press_seq(&c, "C9/0=");
    assert(strcmp(muse_calc_display(&c), "Error") == 0);
    press_seq(&c, "7");
    assert(strcmp(muse_calc_display(&c), "7") == 0);

    press_seq(&c, "C(2+3=");
    assert(strcmp(muse_calc_display(&c), "Error") == 0);
    press_seq(&c, "b)="); /* backspace removes '3', add ')' -> "(2+)" still Error */
    assert(strcmp(muse_calc_display(&c), "Error") == 0);
    press_seq(&c, "C");
    assert(strcmp(muse_calc_display(&c), "0") == 0);

    /* Expression length cap: typing 80 '1's caps at MUSE_CALC_EXPR_CAP - 1 (63). */
    for (int i = 0; i < 80; i++) {
        muse_calc_press(&c, MUSE_CALC_KEY_1);
    }
    assert(strlen(c.expr) == MUSE_CALC_EXPR_CAP - 1);

    /* Formatting edge cases */
    char buf[32];
    muse_calc_format_number(-0.0, buf, sizeof(buf));
    assert(strcmp(buf, "0") == 0);
    muse_calc_format_number(0.3 - 0.1 - 0.2, buf, sizeof(buf));
    assert(strcmp(buf, "0") == 0);
    muse_calc_format_number(1.0 / 3.0, buf, sizeof(buf));
    assert(strcmp(buf, "0.3333333333") == 0);
    muse_calc_format_number(1e12, buf, sizeof(buf));
    assert(strchr(buf, 'e') != NULL);
}

static void test_currency(void)
{
    static const char FIXTURE[] =
        "{\"amount\":1.0,\"base\":\"THB\",\"date\":\"2026-12-24\",\"rates\":{\"INR\":2.7394,\"USD\":0.02949}}";

    /* Cycle order: THB -> INR -> USD -> THB. */
    assert(MUSE_CURR_THB == 0 && strcmp(muse_curr_code_name(MUSE_CURR_THB), "THB") == 0);
    assert(MUSE_CURR_INR == 1 && strcmp(muse_curr_code_name(MUSE_CURR_INR), "INR") == 0);
    assert(MUSE_CURR_USD == 2 && strcmp(muse_curr_code_name(MUSE_CURR_USD), "USD") == 0);

    /* Fetch-on-every-open policy (no 6h gate). */
    assert(muse_curr_should_fetch_on_open(true, false));
    assert(!muse_curr_should_fetch_on_open(true, true));
    assert(!muse_curr_should_fetch_on_open(false, false));
    assert(!muse_curr_should_fetch_on_open(false, true));

    muse_curr_rates_t r;
    memset(&r, 0, sizeof(r));
    char err[64] = "";
    const int64_t t0 = 1798390000LL;
    assert(muse_curr_parse_frankfurter(FIXTURE, strlen(FIXTURE), t0, &r, err, sizeof(err)));
    assert(r.valid);
    assert(r.inr_per_thb_e6 == 2739400LL);
    assert(r.usd_per_thb_e6 == 29490LL);
    assert(strcmp(r.date, "2026-12-24") == 0);

    /* Malformed/wrong-base/truncated rejections keep old cache. */
    muse_curr_rates_t saved = r;
    const char *bad_inputs[] = {
        "",
        "{",
        "{\"amount\":1.0,\"base\":\"USD\",\"date\":\"2026-12-24\",\"rates\":{\"INR\":2.7,\"USD\":0.03}}",
        "{\"amount\":1.0,\"base\":\"THB\",\"date\":\"2026-13-24\",\"rates\":{\"INR\":2.7,\"USD\":0.03}}",
        "{\"amount\":1.0,\"base\":\"THB\",\"date\":\"2026-12-24\",\"rates\":{\"INR\":2.7}}",
        "{\"amount\":1.0,\"base\":\"THB\",\"date\":\"2026-12-24\",\"rates\":{\"INR\":-1,\"USD\":0.03}}",
        "{\"amount\":1.0,\"base\":\"THB\",\"date\":\"2026-12-24\",\"rates\":{\"INR\":0,\"USD\":0.03}}",
        "{\"amount\":1.0,\"base\":\"THB\",\"date\":\"2026-12-24\",\"rates\":{\"INR\":\"2.7\",\"USD\":0.03}}",
        "{\"amount\":1.0,\"base\":\"THB\",\"date\":\"2026-12-24\",\"rates\":{\"INR\":2.7,\"USD\":0.03}} trailing",
    };
    for (size_t i = 0; i < sizeof(bad_inputs) / sizeof(bad_inputs[0]); i++) {
        assert(!muse_curr_parse_frankfurter(bad_inputs[i], strlen(bad_inputs[i]), t0 + 100, &r, err, sizeof(err)));
        assert(memcmp(&r, &saved, sizeof(r)) == 0);
    }

    /* Default pair + cycle both sides with never-same swap rule. */
    muse_curr_t c;
    muse_curr_init(&c);
    assert(c.from == MUSE_CURR_THB && c.to == MUSE_CURR_INR);
    assert(strcmp(c.amount, "0") == 0);

    muse_curr_cycle_from(&c); /* THB->INR hits INR: swaps to INR->THB */
    assert(c.from == MUSE_CURR_INR && c.to == MUSE_CURR_THB);
    muse_curr_cycle_from(&c); /* INR->USD */
    assert(c.from == MUSE_CURR_USD && c.to == MUSE_CURR_THB);
    muse_curr_cycle_from(&c); /* USD->THB hits THB: swaps to THB->USD */
    assert(c.from == MUSE_CURR_THB && c.to == MUSE_CURR_USD);

    muse_curr_cycle_to(&c); /* USD->THB hits THB: swaps to USD->THB */
    assert(c.from == MUSE_CURR_USD && c.to == MUSE_CURR_THB);
    muse_curr_cycle_to(&c); /* THB->INR */
    assert(c.from == MUSE_CURR_USD && c.to == MUSE_CURR_INR);
    muse_curr_cycle_to(&c); /* INR->USD hits USD: swaps to INR->USD */
    assert(c.from == MUSE_CURR_INR && c.to == MUSE_CURR_USD);

    /* Direct setters also enforce never-same. */
    muse_curr_set_from(&c, MUSE_CURR_USD);
    assert(c.from == MUSE_CURR_USD && c.to == MUSE_CURR_INR);
    muse_curr_set_to(&c, MUSE_CURR_USD);
    assert(c.from == MUSE_CURR_INR && c.to == MUSE_CURR_USD);

    /* Reset to THB -> INR and test amount entry incl. hold-0 decimal. */
    muse_curr_init(&c);
    muse_curr_press(&c, MUSE_CURR_KEY_0);
    assert(strcmp(c.amount, "0") == 0); /* no leading 00 */
    muse_curr_hold_zero(&c);
    assert(strcmp(c.amount, "0.") == 0);
    muse_curr_hold_zero(&c);
    assert(strcmp(c.amount, "0.") == 0); /* single decimal only */
    muse_curr_press(&c, MUSE_CURR_KEY_5);
    muse_curr_press(&c, MUSE_CURR_KEY_2);
    muse_curr_press(&c, MUSE_CURR_KEY_9);
    assert(strcmp(c.amount, "0.52") == 0); /* capped at 2 decimals */
    muse_curr_press(&c, MUSE_CURR_KEY_BACKSPACE);
    assert(strcmp(c.amount, "0.5") == 0);
    muse_curr_press(&c, MUSE_CURR_KEY_BACKSPACE);
    assert(strcmp(c.amount, "0.") == 0);
    muse_curr_press(&c, MUSE_CURR_KEY_BACKSPACE);
    assert(strcmp(c.amount, "0") == 0);
    muse_curr_press(&c, MUSE_CURR_KEY_BACKSPACE);
    assert(strcmp(c.amount, "0") == 0);

    /* Type 1234 -> 3,380 (0 decimals >= 1000, matching approved mock). */
    muse_curr_press(&c, MUSE_CURR_KEY_1);
    muse_curr_press(&c, MUSE_CURR_KEY_2);
    muse_curr_press(&c, MUSE_CURR_KEY_3);
    muse_curr_press(&c, MUSE_CURR_KEY_4);
    assert(strcmp(c.amount, "1234") == 0);

    double out = 0.0;
    assert(muse_curr_convert(&c, &r, &out));
    assert_near(out, 3380.4196, 1e-4);
    assert(muse_curr_converted_decimals(out) == 0);
    assert(muse_curr_converted_decimals(999.99) == 2);
    assert(muse_curr_converted_decimals(1000.0) == 0);
    assert(muse_curr_converted_decimals(0.0) == 0);

    char money[32], rate_line[48], entry[32];
    muse_curr_format_money(out, muse_curr_converted_decimals(out), money, sizeof(money));
    assert(strcmp(money, "3,380") == 0);
    muse_curr_format_entry(c.amount, entry, sizeof(entry));
    assert(strcmp(entry, "1,234") == 0);
    assert(muse_curr_format_rate_line(&r, MUSE_CURR_THB, MUSE_CURR_INR, rate_line, sizeof(rate_line)));
    assert(strcmp(rate_line, "1 THB = 2.7394 INR") == 0);

    /* Swap converts INR -> THB (450.46 < 1000 -> 2 decimals). */
    muse_curr_swap(&c);
    assert(c.from == MUSE_CURR_INR && c.to == MUSE_CURR_THB);
    assert(muse_curr_convert(&c, &r, &out));
    assert_near(out, 1234.0 / 2.7394, 1e-6);
    assert(muse_curr_converted_decimals(out) == 2);
    muse_curr_format_money(out, muse_curr_converted_decimals(out), money, sizeof(money));
    assert(strcmp(money, "450.46") == 0);

    /* Clear resets amount to "0". */
    muse_curr_press(&c, MUSE_CURR_KEY_CLEAR);
    assert(strcmp(c.amount, "0") == 0);

    /* Event-ordering simulation for Currency '0' key with CLICK_TRIG:
     *   - Tap '0': PRESSED -> RELEASED (VALUE_CHANGED) -> types one '0'
     *   - Hold '0': PRESSED -> LONG_PRESSED -> RELEASED (VALUE_CHANGED suppressed) -> ONLY '.' */
    muse_curr_zero_gate_t zg = { 0 };
    /* Hold '0' on empty ("0") -> "0." (no extra '0' typed before or after '.') */
    muse_curr_zero_on_pressed(&zg);
    muse_curr_zero_on_long_press(&zg, &c);
    assert(!muse_curr_zero_on_release_key(&zg));
    assert(strcmp(c.amount, "0.") == 0);

    /* Type '5' after "0.", then hold '0' when dot already present -> no change, no '0'. */
    muse_curr_press(&c, MUSE_CURR_KEY_5);
    assert(strcmp(c.amount, "0.5") == 0);
    muse_curr_zero_on_pressed(&zg);
    muse_curr_zero_on_long_press(&zg, &c);
    assert(!muse_curr_zero_on_release_key(&zg));
    assert(strcmp(c.amount, "0.5") == 0);

    /* Hold '0' after "5" -> "5." (regression test: was "50." before CLICK_TRIG fix). */
    muse_curr_press(&c, MUSE_CURR_KEY_CLEAR);
    muse_curr_press(&c, MUSE_CURR_KEY_5);
    muse_curr_zero_on_pressed(&zg);
    muse_curr_zero_on_long_press(&zg, &c);
    assert(!muse_curr_zero_on_release_key(&zg));
    assert(strcmp(c.amount, "5.") == 0);

    /* Hold '0' when trailing dot already present -> no change, no '0'. */
    muse_curr_zero_on_pressed(&zg);
    muse_curr_zero_on_long_press(&zg, &c);
    assert(!muse_curr_zero_on_release_key(&zg));
    assert(strcmp(c.amount, "5.") == 0);

    /* Rapid taps on '0' each type one '0'. */
    muse_curr_press(&c, MUSE_CURR_KEY_CLEAR);
    muse_curr_press(&c, MUSE_CURR_KEY_1);
    for (int i = 0; i < 3; i++) {
        muse_curr_zero_on_pressed(&zg);
        if (muse_curr_zero_on_release_key(&zg)) {
            muse_curr_press(&c, MUSE_CURR_KEY_0);
        }
    }
    assert(strcmp(c.amount, "1000") == 0);

    /* Press lost (e.g. swipe-right back off '0') followed by tap '0' still types one '0'. */
    muse_curr_zero_on_pressed(&zg);
    muse_curr_zero_on_pressed(&zg); /* next press resets gate cleanly */
    assert(muse_curr_zero_on_release_key(&zg));
    muse_curr_press(&c, MUSE_CURR_KEY_0);
    assert(strcmp(c.amount, "10000") == 0);

    /* Clear resets amount to "0" before cap check. */
    muse_curr_press(&c, MUSE_CURR_KEY_CLEAR);
    assert(strcmp(c.amount, "0") == 0);

    /* Length cap check (MUSE_CURR_AMOUNT_MAX_CHARS == 12). */
    for (int i = 0; i < 20; i++) {
        muse_curr_press(&c, MUSE_CURR_KEY_9);
    }
    assert(strlen(c.amount) == MUSE_CURR_AMOUNT_MAX_CHARS);

    /* INR -> USD via THB pivot. */
    muse_curr_press(&c, MUSE_CURR_KEY_CLEAR);
    muse_curr_press(&c, MUSE_CURR_KEY_1);
    muse_curr_press(&c, MUSE_CURR_KEY_0);
    muse_curr_press(&c, MUSE_CURR_KEY_0);
    muse_curr_press(&c, MUSE_CURR_KEY_0);
    muse_curr_set_to(&c, MUSE_CURR_USD);
    assert(c.from == MUSE_CURR_INR && c.to == MUSE_CURR_USD);
    assert(muse_curr_convert(&c, &r, &out));
    assert_near(out, 1000.0 * (0.02949 / 2.7394), 1e-6);

    /* Same-currency pair_rate still works directly even without rates. */
    muse_curr_rates_t empty;
    memset(&empty, 0, sizeof(empty));
    double same_rate = 0.0;
    assert(muse_curr_pair_rate(&empty, MUSE_CURR_USD, MUSE_CURR_USD, &same_rate));
    assert_near(same_rate, 1.0, 1e-9);

    /* Missing rates with different currencies must fail honestly. */
    muse_curr_set_from(&c, MUSE_CURR_THB);
    muse_curr_set_to(&c, MUSE_CURR_INR);
    assert(!muse_curr_convert(&c, &empty, &out));

    /* Amount parsing edge cases. */
    assert_near(muse_curr_parse_amount(""), 0.0, 1e-9);
    assert_near(muse_curr_parse_amount("."), 0.0, 1e-9);
    assert_near(muse_curr_parse_amount("0."), 0.0, 1e-9);
    assert_near(muse_curr_parse_amount("123."), 123.0, 1e-9);
    muse_curr_format_entry(".", entry, sizeof(entry));
    assert(strcmp(entry, "0.") == 0);

    /* Combined two-line footer formatting (rate + bullet + date, honest status). */
    char f1[64], f2[64];
    assert(muse_curr_format_footer(&r, MUSE_CURR_THB, MUSE_CURR_INR, t0 + 12 * 60,
                                   true, false, "", f1, sizeof(f1), f2, sizeof(f2)));
    assert(strcmp(f1, "1 THB = 2.7394 INR \xE2\x80\xA2 24 Dec") == 0);
    assert(strcmp(f2, "updated 12m ago") == 0);

    /* Offline cached conversion still works and footer shows offline, cached. */
    assert(muse_curr_format_footer(&r, MUSE_CURR_THB, MUSE_CURR_INR, t0 + 7200,
                                   false, false, "", f1, sizeof(f1), f2, sizeof(f2)));
    assert(strcmp(f1, "1 THB = 2.7394 INR \xE2\x80\xA2 24 Dec") == 0);
    assert(strcmp(f2, "offline, cached") == 0);

    assert(muse_curr_format_footer(&r, MUSE_CURR_THB, MUSE_CURR_INR, t0,
                                   true, true, "", f1, sizeof(f1), f2, sizeof(f2)));
    assert(strcmp(f2, "Updating...") == 0);

    /* Clock unsynced: never invent an age. */
    assert(muse_curr_format_footer(&r, MUSE_CURR_THB, MUSE_CURR_INR, 0,
                                   true, false, "", f1, sizeof(f1), f2, sizeof(f2)));
    assert(strcmp(f2, "") == 0);

    /* No rates yet: honest error lines. */
    assert(!muse_curr_format_footer(&empty, MUSE_CURR_THB, MUSE_CURR_INR, t0,
                                    false, false, "", f1, sizeof(f1), f2, sizeof(f2)));
    assert(strcmp(f1, "No rate loaded") == 0);
    assert(strcmp(f2, "No rates yet - connect Wi-Fi") == 0);

    /* Existing single-line status helper unchanged. */
    char st[64];
    muse_curr_format_status(&empty, t0, false, false, "", st, sizeof(st));
    assert(strcmp(st, "No rates yet - connect Wi-Fi") == 0);
    muse_curr_format_status(&r, t0, true, true, "", st, sizeof(st));
    assert(strcmp(st, "Updating... (cached 24 Dec)") == 0);
    muse_curr_format_status(&r, t0 + 12 * 60, true, false, "", st, sizeof(st));
    assert(strcmp(st, "Rates 24 Dec | updated 12m ago") == 0);
    muse_curr_format_status(&r, t0 + 2 * 86400, true, false, "", st, sizeof(st));
    assert(strcmp(st, "Rates 24 Dec | updated 2d ago") == 0);
    muse_curr_format_status(&r, t0 + 7200, false, false, "", st, sizeof(st));
    assert(strcmp(st, "Rates 24 Dec | offline, cached") == 0);
    muse_curr_format_status(&r, 0, true, false, "", st, sizeof(st));
    assert(strcmp(st, "Rates 24 Dec") == 0);
}

int main(void)
{
    test_geometry_and_gestures();
    test_calculator_expressions();
    test_currency();
    printf("pam_builtin_apps_harness: OK\n");
    return 0;
}
