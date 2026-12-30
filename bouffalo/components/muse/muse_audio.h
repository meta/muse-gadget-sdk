#pragma once
#include "cJSON.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void muse_audio_init(void);
cJSON *muse_audio_status(void);
void muse_audio_register_commands(cJSON *commands);
cJSON *muse_audio_command(const char *command, cJSON *params, const char *id, uint32_t session);
bool muse_audio_record_start(uint32_t input_epoch);
void muse_audio_record_end(bool cancel);
bool muse_audio_busy(void);
bool muse_audio_recording(void);
uint32_t muse_audio_recording_ms(void);
uint32_t muse_audio_recorded_ms(void);
bool muse_audio_voice_capture(void);
bool muse_audio_play_owned(uint8_t *data, size_t length, uint32_t tts_epoch);
int muse_download_audio(const char *url, uint8_t **data, size_t *length);
/* Takes ownership of an immutable 8 kHz mono PCM16 snapshot on success. */
bool muse_voice_submit_pcm(int16_t *pcm, size_t count, uint32_t session, uint32_t display_scene,
                           uint32_t capture_epoch);
uint32_t muse_voice_capture_epoch(void);
void muse_voice_init(void);
void muse_voice_cancel(void);
bool muse_voice_busy(void);
cJSON *muse_voice_status(void);
#ifdef __cplusplus
}
#endif
