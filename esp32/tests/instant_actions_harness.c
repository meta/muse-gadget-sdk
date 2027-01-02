/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

/* Runs the cases file (test_instant_actions.py writes it) through muse_instant_match/format.
 * One case per line, tab separated: MODE, utterance, expected line.
 *   M  must match and format to the expected text (an FX line's second line starts with "Rates 24 Dec")
 *   N  muse_instant_match() must be false
 *   I  matches, but with invalid rates muse_instant_format() must be false (fall through)
 *   E  matches, but muse_instant_format() must be false with valid rates (an error)
 * A brightness match is formatted as the firmware does: the target from level 50, floor 10. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "muse_instant.h"

#define T0 1766600000LL

static int s_fail;

static void fail(const char *phrase, const char *why, const char *got)
{
    fprintf(stderr, "FAIL [%s]: %s%s%s\n", phrase, why, got ? ": " : "", got ? got : "");
    s_fail++;
}

static void rates(muse_curr_rates_t *r, bool valid)
{
    memset(r, 0, sizeof(*r));
    r->inr_per_thb_e6 = 2739400LL;
    r->usd_per_thb_e6 = 29490LL;
    strcpy(r->date, "2026-12-24");
    r->fetched_epoch = T0;
    r->valid = valid;
}

static bool run(const char *phrase, bool valid_rates, char *line, size_t cap)
{
    muse_instant_t m;
    muse_curr_rates_t r;
    rates(&r, valid_rates);
    if (!muse_instant_match(phrase, &m)) {
        return false;
    }
    if (m.kind == MUSE_INSTANT_BRIGHT) {
        m.a = muse_instant_bright_target(&m, 50, 10);
        m.op = '=';
    }
    return muse_instant_format(&m, &r, T0 + 7200, line, cap);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s cases.tsv\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "r");
    if (!f) {
        perror("cases");
        return 2;
    }
    static char buf[4096];
    int cases = 0;
    while (fgets(buf, sizeof(buf), f)) {
        size_t n = strlen(buf);
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';
        char *phrase = strchr(buf, '\t');
        if (!phrase) continue;
        *phrase++ = '\0';
        char *expect = strchr(phrase, '\t');
        if (!expect) continue;
        *expect++ = '\0';
        char mode = buf[0];
        char line[MUSE_INSTANT_LINE_CAP] = "";
        muse_instant_t m;
        cases++;
        if (mode == 'M') {
            if (!run(phrase, true, line, sizeof(line))) {
                fail(phrase, "did not match or format", NULL);
                continue;
            }
            char want[MUSE_INSTANT_LINE_CAP];
            snprintf(want, sizeof(want), "%s", expect);
            for (char *p = strstr(want, "\\n"); p; p = strstr(p + 1, "\\n")) {
                p[0] = '\n';
                memmove(p + 1, p + 2, strlen(p + 2) + 1);
            }
            if (strcmp(line, want) != 0) {
                fail(phrase, "wrong line", line);
            }
        } else if (mode == 'N') {
            if (muse_instant_match(phrase, &m)) {
                fail(phrase, "matched but must fall through", NULL);
            }
        } else if (mode == 'I') {
            if (!muse_instant_match(phrase, &m)) {
                fail(phrase, "did not match", NULL);
            } else if (run(phrase, false, line, sizeof(line)) || line[0]) {
                fail(phrase, "formatted with invalid rates", line);
            }
        } else if (mode == 'E') {
            if (run(phrase, true, line, sizeof(line)) || line[0]) {
                fail(phrase, "must not format", line);
            }
        }
    }
    fclose(f);
    if (s_fail) {
        fprintf(stderr, "%d failure(s)\n", s_fail);
        return 1;
    }
    printf("instant_actions_harness: OK (%d cases)\n", cases);
    return 0;
}
