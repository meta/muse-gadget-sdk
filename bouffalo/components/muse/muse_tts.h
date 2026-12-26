#pragma once
#include "cJSON.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifdef CONFIG_MUSE_LOCAL_TTS
void muse_tts_init(void);
bool muse_tts_enqueue(const char *text, bool automatic);
bool muse_tts_enqueue_display(const char *text, bool automatic, uint32_t scene);
void muse_tts_cancel(void);
bool muse_tts_busy(void);
bool muse_tts_current(uint32_t epoch);
void muse_tts_playback_done(uint32_t epoch, const char *error, uint32_t samples);
cJSON *muse_tts_status(void);
cJSON *muse_tts_configure(cJSON *params);
#else
static inline void muse_tts_init(void) {}
static inline bool muse_tts_enqueue(const char *text, bool automatic)
{
    (void)text;
    (void)automatic;
    return false;
}
static inline bool muse_tts_enqueue_display(const char *text, bool automatic, uint32_t scene)
{
    (void)scene;
    return muse_tts_enqueue(text, automatic);
}
static inline void muse_tts_cancel(void) {}
static inline bool muse_tts_busy(void)
{
    return false;
}
static inline bool muse_tts_current(uint32_t epoch)
{
    (void)epoch;
    return false;
}
static inline void muse_tts_playback_done(uint32_t epoch, const char *error, uint32_t samples)
{
    (void)epoch;
    (void)error;
    (void)samples;
}
static inline cJSON *muse_tts_status(void)
{
    cJSON *result = cJSON_CreateObject();
    if (result) {
        cJSON_AddBoolToObject(result, "configured", false);
        cJSON_AddBoolToObject(result, "automatic", false);
    }
    return result;
}
static inline cJSON *muse_tts_configure(cJSON *params)
{
    (void)params;
    return NULL;
}
#endif
#ifdef __cplusplus
}
#endif
