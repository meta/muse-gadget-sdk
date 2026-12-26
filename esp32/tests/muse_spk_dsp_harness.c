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

/*
 * Host harness for muse_spk_dsp.c (tests/test_muse_spk_dsp.py): the chain's
 * ceilings, a settings change mid-signal, its settings (NVS blob, range
 * check) and the speaker's volume map.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1   /* M_PI and clock_gettime: glibc declares it only with this (macOS and newlib do anyway) */
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "muse_spk_dsp.h"

#define RATE 16000
#define FRAME 160   /* 10 ms */

/* ---- signals ---- */

static unsigned s_rng = 1;
static double urand(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return ((s_rng >> 8) + 0.5) / 16777216.0;
}

/* The torture mix: full-scale noise, a 3 kHz tone, clicks, a square wave, spikes over a hum, chirps. */
static int16_t torture_sample(long i)
{
    int seg = (int)((i / 4000) % 6);
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    double t = (double)i / RATE, v;
    switch (seg) {
    case 0: v = (int)(s_rng % 65536) - 32768; break;
    case 1: v = 32767 * sin(2 * M_PI * 3000 * t); break;
    case 2: v = (i % 400 < 4) ? 32767 : 0; break;
    case 3: v = 32767 * (i % 16 < 8 ? 1 : -1); break;
    case 4: v = ((s_rng >> 3) % 2000 == 0) ? -32768 : 300; break;
    default: v = 32767 * sin(2 * M_PI * (200 + 3000 * fmod(t, 1.0)) * t); break;
    }
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static void cfg_from(muse_spk_dsp_cfg_t *c, char **a)
{
    muse_spk_dsp_defaults(c);
    c->hpf_hz = (float)atof(a[0]);
    c->thr_db = (float)atof(a[1]);
    c->ratio = (float)atof(a[2]);
    c->makeup_db = (float)atof(a[3]);
    c->ceil_db = (float)atof(a[4]);
}

static void stats_line(muse_spk_dsp_t *d)
{
    muse_spk_dsp_stats_t s;
    muse_spk_dsp_stats(d, &s, false);
    printf("stats %.3f %.3f %.3f %.3f %.3f\n", s.comp_gr_avg, s.comp_gr_max, s.lim_gr_max, s.lim_pct, s.out_peak_db);
}

int main(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "bass")) {
        muse_spk_chain_t full_range = { 0 }, high_passed = { 0 };
        double phase = 0, input_sq = 0, full_range_sq = 0, high_passed_sq = 0;
        size_t measured = 0;
        int16_t input[FRAME], a[FRAME], b[FRAME];
        for (int frame = 0; frame < RATE * 2 / FRAME; frame++) {
            for (int i = 0; i < FRAME; i++) {
                input[i] = (int16_t)(2200 * sin(phase));
                phase += 2.0 * M_PI * 150 / RATE;
                a[i] = b[i] = input[i];
            }
            muse_spk_dsp_cfg_t cfg;
            bool on;
            muse_spk_dsp_config(&cfg, &on, NULL);
            cfg.hpf_hz = 0;
            muse_spk_dsp_set(&cfg);
            muse_spk_chain_run(&full_range, a, FRAME, RATE);
            cfg.hpf_hz = 700;
            muse_spk_dsp_set(&cfg);
            muse_spk_chain_run(&high_passed, b, FRAME, RATE);
            if (frame >= RATE / FRAME) {
                for (int i = 0; i < FRAME; i++) {
                    input_sq += (double)input[i] * input[i];
                    full_range_sq += (double)a[i] * a[i];
                    high_passed_sq += (double)b[i] * b[i];
                }
                measured += FRAME;
            }
        }
        printf("%.1f %.1f %.1f\n", sqrt(input_sq / measured), sqrt(full_range_sq / measured),
               sqrt(high_passed_sq / measured));
        return 0;
    }
    if (!strcmp(c, "lite")) {
        muse_spk_chain_t regular = { 0 };
        double phase = 0, regular_sq = 0, tuned_sq = 0;
        size_t measured = 0;
        int peak = 0;
        int16_t a[FRAME], b[FRAME];
        muse_spk_eq_t eq = { 0 };
        muse_spk_eq_cfg_t eq_cfg;
        muse_spk_eq_defaults(&eq_cfg);
        eq_cfg.band_db[0] = 6;
        eq_cfg.boost_db = MUSE_SPK_EQ_MAX_BOOST_DB;
        muse_spk_eq_preview(&eq_cfg);
        for (int frame = 0; frame < RATE * 2 / FRAME; frame++) {
            for (int i = 0; i < FRAME; i++) {
                int16_t sample = (int16_t)(500 * sin(phase));
                phase += 2.0 * M_PI * 150 / RATE;
                a[i] = b[i] = sample;
            }
            muse_spk_chain_run(&regular, a, FRAME, RATE);
            muse_spk_eq_process(&eq, b, FRAME, RATE);
            if (frame >= RATE / FRAME) {
                for (int i = 0; i < FRAME; i++) {
                    regular_sq += (double)a[i] * a[i];
                    tuned_sq += (double)b[i] * b[i];
                    if (abs(b[i]) > peak) peak = abs(b[i]);
                }
                measured += FRAME;
            }
        }
        printf("%.1f %.1f %d\n", sqrt(regular_sq / measured), sqrt(tuned_sq / measured), peak);
        return 0;
    }
    if (!strcmp(c, "eq")) {
        muse_spk_eq_cfg_t cfg, decoded;
        muse_spk_eq_defaults(&cfg);
        uint8_t blob[MUSE_SPK_EQ_BLOB_LEN];
        cfg.band_db[0] = 6;
        cfg.boost_db = MUSE_SPK_EQ_MAX_BOOST_DB;
        muse_spk_eq_blob_pack(&cfg, blob);
        bool blob_ok = muse_spk_eq_blob_unpack(blob, sizeof(blob), &decoded);
        blob[2] = 7;
        bool bad_blob_ok = muse_spk_eq_blob_unpack(blob, sizeof(blob), &decoded);
        muse_spk_eq_t flat = { 0 }, boosted = { 0 }, limited = { 0 };
        muse_spk_eq_defaults(&cfg);
        muse_spk_eq_preview(&cfg);
        double flat_sq = 0, boosted_sq = 0, phase = 0;
        size_t measured = 0;
        int16_t pcm[FRAME];
        for (int frame = 0; frame < RATE * 2 / FRAME; frame++) {
            for (int i = 0; i < FRAME; i++) {
                pcm[i] = (int16_t)(1200 * sin(phase));
                phase += 2.0 * M_PI * 100 / RATE;
            }
            muse_spk_eq_process(&flat, pcm, FRAME, RATE);
            if (frame >= RATE / FRAME) {
                for (int i = 0; i < FRAME; i++) flat_sq += (double)pcm[i] * pcm[i];
                measured += FRAME;
            }
        }
        cfg.band_db[0] = 6;
        cfg.boost_db = MUSE_SPK_EQ_MAX_BOOST_DB;
        muse_spk_eq_preview(&cfg);
        phase = 0;
        int peak = 0;
        for (int frame = 0; frame < RATE * 2 / FRAME; frame++) {
            for (int i = 0; i < FRAME; i++) {
                pcm[i] = (int16_t)(1200 * sin(phase));
                phase += 2.0 * M_PI * 100 / RATE;
            }
            muse_spk_eq_process(&boosted, pcm, FRAME, RATE);
            if (frame >= RATE / FRAME) {
                for (int i = 0; i < FRAME; i++) {
                    boosted_sq += (double)pcm[i] * pcm[i];
                    if (abs(pcm[i]) > peak) peak = abs(pcm[i]);
                }
            }
        }
        cfg.band_db[2] = 6;
        muse_spk_eq_preview(&cfg);
        phase = 0;
        int limited_peak = 0;
        for (int frame = 0; frame < RATE * 2 / FRAME; frame++) {
            for (int i = 0; i < FRAME; i++) {
                pcm[i] = (int16_t)(32000 * sin(phase));
                phase += 2.0 * M_PI * 1000 / RATE;
            }
            muse_spk_eq_process(&limited, pcm, FRAME, RATE);
            if (frame >= RATE / FRAME) {
                for (int i = 0; i < FRAME; i++) {
                    if (abs(pcm[i]) > limited_peak) limited_peak = abs(pcm[i]);
                }
            }
        }
        bool invalid_ok;
        cfg.band_db[0] = 7;
        invalid_ok = muse_spk_eq_settings_ok(&cfg);
        cfg.band_db[0] = 6;
        cfg.boost_db = MUSE_SPK_EQ_MAX_BOOST_DB + 1;
        bool invalid_boost_ok = muse_spk_eq_settings_ok(&cfg);
        printf("eq %.1f %.1f %d %d blob=%d bad_blob=%d valid=%d invalid=%d invalid_boost=%d max_boost=%d\n",
               sqrt(flat_sq / measured),
               sqrt(boosted_sq / measured), peak, limited_peak, blob_ok, bad_blob_ok,
               muse_spk_eq_settings_ok(&decoded), invalid_ok, invalid_boost_ok, MUSE_SPK_EQ_MAX_BOOST_DB);
        return 0;
    }
    if (!strcmp(c, "eq_restore")) {
        muse_spk_eq_cfg_t committed, preview, restored;
        muse_spk_eq_defaults(&committed);
        committed.band_db[0] = 2;
        committed.boost_db = 3;
        assert(muse_spk_eq_set(&committed));
        preview = committed;
        preview.band_db[3] = 5;
        preview.boost_db = 18;
        assert(muse_spk_eq_preview(&preview));
        muse_spk_eq_restore();
        muse_spk_eq_config(&restored, NULL);
        printf("%d %d %d\n", restored.boost_db, restored.band_db[0], restored.band_db[3]);
        return 0;
    }
    if (!strcmp(c, "bands")) {
        static const double hz[MUSE_SPK_EQ_BANDS] = { 100, 300, 1000, 3000, 6000 };
        double ratios[MUSE_SPK_EQ_BANDS];
        muse_spk_eq_cfg_t cfg;
        int16_t pcm[FRAME];
        for (int band = 0; band < MUSE_SPK_EQ_BANDS; band++) {
            muse_spk_eq_t eq = { 0 };
            double phase = 0, flat_sq = 0;
            size_t measured = 0;
            muse_spk_eq_defaults(&cfg);
            muse_spk_eq_preview(&cfg);
            for (int frame = 0; frame < RATE * 2 / FRAME; frame++) {
                for (int i = 0; i < FRAME; i++) {
                    pcm[i] = (int16_t)(2000 * sin(phase));
                    phase += 2.0 * M_PI * hz[band] / RATE;
                }
                muse_spk_eq_process(&eq, pcm, FRAME, RATE);
                if (frame >= RATE / FRAME) {
                    for (int i = 0; i < FRAME; i++) flat_sq += (double)pcm[i] * pcm[i];
                    measured += FRAME;
                }
            }
            double flat_rms = sqrt(flat_sq / measured), band_sq = 0;
            measured = 0;
            memset(&eq, 0, sizeof(eq));
            muse_spk_eq_defaults(&cfg);
            cfg.band_db[band] = 6;
            muse_spk_eq_preview(&cfg);
            phase = 0;
            for (int frame = 0; frame < RATE * 2 / FRAME; frame++) {
                for (int i = 0; i < FRAME; i++) {
                    pcm[i] = (int16_t)(2000 * sin(phase));
                    phase += 2.0 * M_PI * hz[band] / RATE;
                }
                muse_spk_eq_process(&eq, pcm, FRAME, RATE);
                if (frame >= RATE / FRAME) {
                    for (int i = 0; i < FRAME; i++) band_sq += (double)pcm[i] * pcm[i];
                    measured += FRAME;
                }
            }
            ratios[band] = sqrt(band_sq / measured) / flat_rms;
        }
        printf("bands");
        for (int i = 0; i < MUSE_SPK_EQ_BANDS; i++) printf(" %.3f", ratios[i]);
        printf("\n");
        return 0;
    }
    if (!strcmp(c, "torture") && argc == 8) {  /* torture SEED  HPF THR RATIO MAKEUP CEIL: loud mixed signals, the peak */
        muse_spk_dsp_cfg_t cfg;
        cfg_from(&cfg, argv + 3);
        muse_spk_dsp_t d;
        muse_spk_dsp_init(&d, &cfg, RATE);
        s_rng = (unsigned)atoi(argv[2]) * 2654435761u + 1;
        int peak = 0;
        int16_t buf[FRAME];
        for (long i = 0; i < RATE * 20; i += FRAME) {
            for (int k = 0; k < FRAME; k++) buf[k] = torture_sample(i + k);
            muse_spk_dsp_process(&d, buf, FRAME);
            for (int k = 0; k < FRAME; k++) if (abs(buf[k]) > peak) peak = abs(buf[k]);
        }
        printf("peak %d\n", peak);
        stats_line(&d);
        return 0;
    }
    if (!strcmp(c, "ceiling")) {               /* the defaults under every hostile input: the largest output sample */
        muse_spk_dsp_cfg_t cfg;
        muse_spk_dsp_defaults(&cfg);
        int worst = 0;
        const char *names[] = { "noise", "sweep", "clicks", "torture", "square", "dc_steps" };
        for (int kind = 0; kind < 6; kind++) {
            for (unsigned seed = 1; seed <= 3; seed++) {
                muse_spk_dsp_t d;
                muse_spk_dsp_init(&d, &cfg, RATE);
                s_rng = seed * 2654435761u + 7;
                int peak = 0;
                int16_t buf[FRAME];
                double ph = 0;
                for (long i = 0; i < RATE * 10; i += FRAME) {
                    for (int k = 0; k < FRAME; k++) {
                        long j = i + k;
                        double v;
                        double t = (double)j / RATE;
                        switch (kind) {
                        case 0: v = (urand() * 2 - 1) * 32768; break;                                   /* full-scale noise */
                        case 1: ph += 2 * M_PI * 50 * pow(7000.0 / 50, fmod(t, 2.0) / 2.0) / RATE; v = 32767 * sin(ph); break;
                        case 2: v = (j % (37 + seed * 11)) == 0 ? (seed & 1 ? 32767 : -32768) : 0; break;   /* clicks on silence */
                        case 3: v = torture_sample(j); break;
                        case 4: v = (j / (4 + seed)) % 2 ? 32767 : -32768; break;                        /* full-scale squares */
                        default: v = ((j / 800) % 2 ? 32767 : -32768) * (urand() > 0.5 ? 1 : 0.2); break;
                        }
                        buf[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
                    }
                    muse_spk_dsp_process(&d, buf, FRAME);
                    for (int k = 0; k < FRAME; k++) if (abs(buf[k]) > peak) peak = abs(buf[k]);
                }
                printf("ceiling %s %u %d\n", names[kind], seed, peak);
                if (peak > worst) worst = peak;
            }
        }
        printf("worst %d\n", worst);
        return 0;
    }
    if (!strcmp(c, "retune")) {                /* a settings change mid-signal: no jump (state kept) */
        muse_spk_dsp_cfg_t cfg, b;
        muse_spk_dsp_defaults(&cfg);
        b = cfg;
        b.thr_db = -24;
        b.ratio = 3;
        b.makeup_db = 12;
        b.hpf_hz = 500;
        muse_spk_dsp_t d;
        muse_spk_dsp_init(&d, &cfg, RATE);
        int16_t prev = 0;
        int worst = 0, worst_at = 0;
        for (int i = 0; i < RATE; i++) {
            if (i == RATE / 2) muse_spk_dsp_retune(&d, &b);
            int16_t s = (int16_t)lround(8000 * sin(2 * M_PI * 1000 * i / RATE));
            muse_spk_dsp_process(&d, &s, 1);
            int st = abs(s - prev);
            if (i > RATE / 4 && st > worst) { worst = st; worst_at = i; }
            prev = s;
        }
        /* a 1 kHz sine's largest sample-to-sample step at the output's level: 2 sin(pi/16) x amplitude */
        printf("retune largest step %d at %d\n", worst, worst_at);
        return 0;
    }
    if (!strcmp(c, "config")) {                /* the shared settings: defaults, set, enable, the range check */
        muse_spk_dsp_cfg_t cfg;
        bool on;
        uint32_t g0, g1, g2;
        muse_spk_dsp_config(&cfg, &on, &g0);
        printf("default %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f on=%d\n", cfg.hpf_hz, cfg.thr_db, cfg.ratio, cfg.makeup_db,
               cfg.attack_ms, cfg.release_ms, cfg.ceil_db, cfg.lim_release_ms, on);
        cfg.hpf_hz = 500;
        muse_spk_dsp_set(&cfg);
        muse_spk_dsp_config(&cfg, &on, &g1);
        muse_spk_dsp_enable(false);
        muse_spk_dsp_config(NULL, &on, &g2);
        printf("set %.1f gen_changed=%d off=%d gen_changed2=%d even=%d\n", cfg.hpf_hz, g1 != g0, !on, g2 != g1,
               (g1 % 2 == 0) && (g2 % 2 == 0));
        printf("ok %d %d %d %d %d %d %d\n", muse_spk_dsp_settings_ok(700, -30, 4, 20), muse_spk_dsp_settings_ok(0, -30, 4, 20),
               muse_spk_dsp_settings_ok(40, -30, 4, 20), muse_spk_dsp_settings_ok(700, 1, 4, 20),
               muse_spk_dsp_settings_ok(700, -30, 0.5f, 20), muse_spk_dsp_settings_ok(700, -30, 4, 31),
               muse_spk_dsp_settings_ok(4000, -60, 20, 0));
        printf("ok_nan %d\n", muse_spk_dsp_settings_ok(NAN, -30, 4, 20) || muse_spk_dsp_settings_ok(700, NAN, 4, 20) ||
                                  muse_spk_dsp_settings_ok(700, -30, NAN, 20) || muse_spk_dsp_settings_ok(700, -30, 4, NAN));
        return 0;
    }
    if (!strcmp(c, "blob")) {                  /* blob HEX...: unpack each (over the defaults); "pack" packs the defaults */
        for (int i = 2; i < argc; i++) {
            muse_spk_dsp_cfg_t cfg;
            muse_spk_dsp_defaults(&cfg);
            bool on = true;
            if (!strcmp(argv[i], "pack")) {
                uint8_t b[MUSE_SPK_DSP_BLOB_LEN];
                cfg.hpf_hz = 500;
                cfg.makeup_db = 12.5f;
                muse_spk_dsp_blob_pack(&cfg, false, b);
                printf("pack ");
                for (int k = 0; k < MUSE_SPK_DSP_BLOB_LEN; k++) printf("%02x", b[k]);
                printf("\n");
                continue;
            }
            uint8_t b[64];
            size_t n = strlen(argv[i]) / 2;
            for (size_t k = 0; k < n && k < sizeof(b); k++) {
                unsigned v;
                sscanf(argv[i] + 2 * k, "%2x", &v);
                b[k] = (uint8_t)v;
            }
            bool ok = muse_spk_dsp_blob_unpack(b, n, &cfg, &on);
            printf("unpack %d %.2f %.2f %.2f %.2f on=%d\n", ok, cfg.hpf_hz, cfg.thr_db, cfg.ratio, cfg.makeup_db, on);
        }
        return 0;
    }
    if (!strcmp(c, "volmap") && argc == 6) {   /* volmap TOP PA_V DAC_V PA_GAIN: volume -> curve dB -> register */
        double top = atof(argv[2]), hw = muse_spk_hw_gain_db(atof(argv[3]), atof(argv[4]), atof(argv[5]));
        printf("hw %.4f\n", hw);
        for (int v = 0; v <= 100; v++) {
            double db = muse_spk_vol_db(v, top);
            int reg = muse_spk_dac_reg_of_db(db - hw);
            printf("vol %d %.2f %d %.1f\n", v, db, reg, muse_spk_dac_db(reg));
        }
        return 0;
    }
    return 2;
}
