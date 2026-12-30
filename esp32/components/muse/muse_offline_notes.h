#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MUSE_OFFLINE_PACKET_BYTES 30
#define MUSE_OFFLINE_MAX_FRAMES (16000u * 180u)

bool muse_offline_init(void (*feed)(void));
unsigned muse_offline_count(void);
bool muse_offline_fits(size_t frames);
bool muse_offline_save(const int16_t *pcm, const int16_t *extra, size_t split, size_t frames, uint64_t unix_ms,
                       bool (*wanted)(void));
bool muse_offline_save_opus(const uint8_t *const *segs, size_t seg_packets, size_t packet_count, size_t frames,
                            uint64_t unix_ms, bool (*wanted)(void));
bool muse_offline_load(int16_t **pcm, size_t *frames, uint64_t *unix_ms);
bool muse_offline_load_opus(uint8_t **opus, size_t *packet_count, size_t *frames, uint64_t *unix_ms);
bool muse_offline_pop(void);
bool muse_offline_forget(void);
