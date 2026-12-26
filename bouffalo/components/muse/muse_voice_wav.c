#include "muse_voice_wav.h"
#include <string.h>

static void put32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(value >> (i * 8));
}

size_t muse_voice_wav_read(const int16_t *pcm, size_t count, size_t offset,
                           uint8_t *output, size_t capacity)
{
    if (!pcm || !count || count > 120000 || !output)
        return 0;
    size_t length = 44 + count * 4;
    if (offset >= length)
        return 0;
    size_t bytes = length - offset;
    if (bytes > capacity)
        bytes = capacity;
    uint8_t header[44] = {0};
    memcpy(header, "RIFF", 4);
    put32(header + 4, (uint32_t)length - 8);
    memcpy(header + 8, "WAVEfmt ", 8);
    put32(header + 16, 16);
    header[20] = header[22] = 1;
    put32(header + 24, 16000);
    put32(header + 28, 32000);
    header[32] = 2;
    header[34] = 16;
    memcpy(header + 36, "data", 4);
    put32(header + 40, (uint32_t)count * 4);
    for (size_t i = 0; i < bytes; i++) {
        size_t at = offset + i;
        if (at < sizeof(header)) {
            output[i] = header[at];
            continue;
        }
        at -= sizeof(header);
        size_t sample = at / 4;
        int32_t value = pcm[sample];
        if (at % 4 >= 2)
            value = (value + pcm[sample + 1 < count ? sample + 1 : sample]) / 2;
        output[i] = (uint8_t)((uint16_t)value >> ((at % 2) * 8));
    }
    return bytes;
}
