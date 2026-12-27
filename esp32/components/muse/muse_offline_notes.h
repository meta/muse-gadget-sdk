#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool muse_offline_init(void (*feed)(void));
unsigned muse_offline_count(void);
bool muse_offline_fits(size_t frames);
bool muse_offline_save(const int16_t *pcm, const int16_t *extra, size_t split, size_t frames, uint64_t unix_ms,
                       bool (*wanted)(void));
bool muse_offline_load(int16_t **pcm, size_t *frames, uint64_t *unix_ms);
bool muse_offline_pop(void);
bool muse_offline_forget(void);
