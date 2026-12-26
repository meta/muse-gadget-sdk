#pragma once
/* Narrow hooks between the core and optional media component. */
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#ifdef __cplusplus
extern "C" {
#endif
#ifdef CONFIG_MUSE_MEDIA
bool muse_media_button_read(unsigned pin, bool *high);
void muse_media_init(void);
void muse_media_register(cJSON *commands);
bool muse_media_invoke(const char *command, cJSON *params, const char *id, uint32_t generation,
                       cJSON **result);
void muse_media_pairing(bool pending);
void muse_media_boot_state(bool pressed);
bool muse_media_operation_current(uint32_t generation);
#else
static inline bool muse_media_button_read(unsigned pin, bool *high)
{
    (void)pin;
    (void)high;
    return false;
}
static inline void muse_media_init(void) {}
static inline void muse_media_register(cJSON *commands)
{
    (void)commands;
}
static inline void muse_media_pairing(bool pending)
{
    (void)pending;
}
static inline void muse_media_boot_state(bool pressed)
{
    (void)pressed;
}
static inline bool muse_media_operation_current(uint32_t generation)
{
    (void)generation;
    return true;
}
#endif
#ifdef __cplusplus
}
#endif
