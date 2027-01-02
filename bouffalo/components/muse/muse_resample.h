#pragma once
#include <stddef.h>
#include <stdint.h>

/* Streaming mono PCM16 interpolation, 8 kHz to 24 kHz. */
typedef struct {
    int16_t history[21];
    unsigned head;
} muse_resample3_t;
void muse_resample3_reset(muse_resample3_t *state);
/* Output must have room for count * 3 samples. State survives input chunks. */
void muse_resample3_process(muse_resample3_t *state, const int16_t *input,
                            size_t count, int16_t *output);
