#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Read a virtual 16 kHz mono PCM16 WAV from immutable 8 kHz mono samples.
 * Arbitrary byte offsets are supported, including split headers and samples. */
size_t muse_voice_wav_read(const int16_t *pcm, size_t count, size_t offset,
                           uint8_t *output, size_t capacity);
#ifdef __cplusplus
}
#endif
