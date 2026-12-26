#include "muse_resample.h"
#include <string.h>

/* 63-tap Hamming-windowed sinc, cutoff 3400 Hz at 24000 Hz.
 * Three Q15 polyphase rows, each normalized to unity DC gain. The causal
 * filter delay is 31 output samples (1.29 ms); no full-clip buffer is used. */
static const int16_t taps[3][21] = {
    {51, -23, -53, 246, -584, 1004, -1321, 1224, -208, -3059, 24224,
     15138, -5687, 2487, -756, -142, 471, -457, 303, -151, 61},
    {86, -121, 146, -69, -228, 829, -1731, 2815, -3863, 4625, 27790,
     4625, -3863, 2815, -1731, 829, -228, -69, 146, -121, 86},
    {61, -151, 303, -457, 471, -142, -756, 2487, -5687, 15138, 24224,
     -3059, -208, 1224, -1321, 1004, -584, 246, -53, -23, 51},
};

void muse_resample3_reset(muse_resample3_t *state)
{
    memset(state, 0, sizeof(*state));
}

void muse_resample3_process(muse_resample3_t *state, const int16_t *input,
                            size_t count, int16_t *output)
{
    for (size_t i = 0; i < count; ++i) {
        state->history[state->head] = input[i];
        for (unsigned phase = 0; phase < 3; ++phase) {
            unsigned at = state->head;
            int64_t sum = 0;
            for (unsigned k = 0; k < 21; ++k) {
                sum += (int32_t)state->history[at] * taps[phase][k];
                at = at ? at - 1 : 20;
            }
            int64_t value = sum >= 0 ? (sum + 16384) / 32768
                                     : -((-sum + 16384) / 32768);
            if (value > INT16_MAX)
                value = INT16_MAX;
            else if (value < INT16_MIN)
                value = INT16_MIN;
            *output++ = (int16_t)value;
        }
        state->head = (state->head + 1) % 21;
    }
}
