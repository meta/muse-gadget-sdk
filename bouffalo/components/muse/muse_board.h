#pragma once
/* Project hardware boundary, modeled on Muse's board backends.
 * No ESP-IDF/LVGL types: this implementation uses Bouffalo's SDK.
 */
#include <stdbool.h>
#include <stdint.h>
typedef struct {
    bool reset_i2s, prepare, bclk, raw_dac, feedback, speaker;
    unsigned volume;
} muse_audio_hw_config_t;
/* Return true when the board owns sampling of a shared button pin. */
bool muse_board_button_read(unsigned pin, bool *high);
const char *muse_board_codec_name(void);
int muse_board_speaker_gpio(void);
const char *muse_board_audio_clock_source(bool bclk);
int muse_board_audio_init(void);
unsigned muse_board_pcm_playback_rate(unsigned source_rate);
bool muse_board_audio_start(bool speaker, unsigned rate, unsigned channels,
                            const muse_audio_hw_config_t *config);
void muse_board_audio_clock(unsigned divider);
unsigned muse_board_audio_reference_hz(void);
void muse_board_speaker_enable(bool enabled);
bool muse_board_speaker_enabled(void);
const char *muse_board_display_name(void);
int muse_board_display_init(uint16_t *pixels, void (*frame_cycle)(void));
int muse_board_display_submit(uint16_t *pixels);
void *muse_board_display_active(void);
void muse_board_display_timing(uint32_t *clock, uint32_t *pixels);
