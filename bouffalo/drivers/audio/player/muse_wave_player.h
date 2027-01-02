/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MUSE_WAVE_PLAYER_H
#define MUSE_WAVE_PLAYER_H

#ifdef __cplusplus
extern "C" {
#endif

/* Keep the SDK's base audio API and types; declare only the local extensions. */
#include "wave_player.h"

/* The maintained engine retains its volume snapshot and software-mute API;
 * controls are applied through the SDK's channel-aware audio_controls API. */
int wave_player_set_mute(bool mute);
int wave_player_set_volume(uint8_t volume);
int wave_player_set_record_volume(uint8_t volume);
int wave_player_set_record_pga(uint8_t pga);
uint8_t wave_player_get_volume(void);
bool wave_player_get_mute(void);

#ifdef CONFIG_WAVE_PLAYER_I2S_DSP_LR_MERGE
#define WAVE_PLAYER_I2S_DSP_LR_MERGE CONFIG_WAVE_PLAYER_I2S_DSP_LR_MERGE
#else
#define WAVE_PLAYER_I2S_DSP_LR_MERGE 0
#endif

/* Hold playback clocks/DMA until both halves have been primed. Independent
 * capture continues to use the SDK-compatible wave_player_config() API. */
void wave_player_prepare(uint32_t samplerate_hz, uint32_t tx_block_bytes,
                         uint32_t rx_block_bytes, uint8_t channels);

#if WAVE_PLAYER_ENABLE_REC
/* These policies belong to the local player. New SDK headers expose raw
 * multichannel capture instead of mono selection and hardware loopback. */
#ifndef WAVE_PLAYER_REC_MONO_SOURCE
#ifdef CONFIG_WAVE_PLAYER_REC_MONO_SOURCE
#define WAVE_PLAYER_REC_MONO_SOURCE CONFIG_WAVE_PLAYER_REC_MONO_SOURCE
#else
#define WAVE_PLAYER_REC_MONO_SOURCE 0U
#endif
#endif
#ifndef WAVE_PLAYER_ENABLE_REC_LOOPBACK
#ifdef CONFIG_WAVE_PLAYER_ENABLE_REC_LOOPBACK
#define WAVE_PLAYER_ENABLE_REC_LOOPBACK CONFIG_WAVE_PLAYER_ENABLE_REC_LOOPBACK
#else
#define WAVE_PLAYER_ENABLE_REC_LOOPBACK 0
#endif
#endif
#ifndef WAVE_PLAYER_REC_LOOPBACK_SOURCE
#ifdef CONFIG_WAVE_PLAYER_REC_LOOPBACK_SOURCE
#define WAVE_PLAYER_REC_LOOPBACK_SOURCE CONFIG_WAVE_PLAYER_REC_LOOPBACK_SOURCE
#else
#define WAVE_PLAYER_REC_LOOPBACK_SOURCE 0U
#endif
#endif

/* Borrowed mono PCM from the selected slot; called by the capture task.
 * This deliberately differs from the SDK's raw wave_player_rec_cb_t API. */
typedef void (*muse_wave_player_mono_cb_t)(const int16_t *samples,
                                         uint32_t count, uint32_t sample_rate_hz,
                                         void *user_data);
int muse_wave_player_rec_set_callback(muse_wave_player_mono_cb_t cb, void *user_data);
/* DSP: zero-based slot; standard I2S: 0=left, 1=right, 2=average.
 * Changes take effect on the next capture DMA message. */
int wave_player_rec_set_mono_source(uint8_t source);
#if WAVE_PLAYER_ENABLE_REC_LOOPBACK
int wave_player_rec_loopback_set_callback(muse_wave_player_mono_cb_t cb, void *user_data);
int wave_loopback_enable(bool enable);
bool wave_loopback_is_enabled(void);
/* DSP: zero-based slot; standard I2S: 0=left, 1=right. */
int wave_player_rec_set_loopback_source(uint8_t source);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
