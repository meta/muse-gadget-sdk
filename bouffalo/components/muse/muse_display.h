#pragma once
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>
#define MUSE_DISPLAY_MAX_PAGES 256
#ifndef MUSE_SCREEN_WIDTH
#define MUSE_SCREEN_WIDTH 1024
#endif
#ifndef MUSE_SCREEN_HEIGHT
#define MUSE_SCREEN_HEIGHT 600
#endif
#ifdef __cplusplus
extern "C" {
#endif
void muse_display_init(void);
/* Reply pages are scene-owned; stale speech cannot replace newer content. */
uint32_t muse_display_reply(const char *text);
unsigned muse_display_reply_breaks(uint32_t owner, const char *text, uint16_t *ends);
void muse_display_reply_page(uint32_t owner, unsigned page);
bool muse_display_ready(void);
cJSON *muse_display_status(void);
/* Scene-owned operation status; later explicit display commands take priority.
 * owner=0 starts a status. finish_ms=0 stays active, otherwise returns home.
 * force=false preserves an explicit image/text scene when starting. */
uint32_t muse_display_audio_caption(const char *message, uint32_t owner, uint32_t finish_ms,
                                    bool force);
typedef enum {
    MUSE_AUDIO_TIMER_ELAPSED,
    MUSE_AUDIO_TIMER_OFF,
    MUSE_AUDIO_TIMER_RECORDING
} muse_audio_timer_t;
/* Preparation has no timer; recording uses captured samples as its clock. */
uint32_t muse_display_audio_caption_timed(const char *message, uint32_t owner, uint32_t finish_ms,
                                          bool force, muse_audio_timer_t timer);
uint32_t muse_display_pairing_caption(const char *message, uint32_t owner, bool waiting);
void muse_display_register_commands(cJSON *commands);
cJSON *muse_display_command(const char *command, cJSON *params, const char *request_id,
                            uint32_t generation);
bool muse_noise_session_current(uint32_t generation);
uint32_t muse_noise_session_id(void);
void muse_noise_queue_result(uint32_t generation, const char *request_id, cJSON *result);
int muse_download_image(const char *url, uint8_t **data, size_t *length);
enum {
    MUSE_IMAGE_URL = -1,
    MUSE_IMAGE_CONNECT = -2,
    MUSE_IMAGE_WRITE = -3,
    MUSE_IMAGE_STATUS = -4,
    MUSE_IMAGE_HEADERS = -5,
    MUSE_IMAGE_LIMIT = -6,
    MUSE_IMAGE_ENCODING = -7,
    MUSE_IMAGE_REDIRECT = -8,
    MUSE_IMAGE_HTTP = -9,
    MUSE_IMAGE_MEMORY = -10,
    MUSE_IMAGE_BODY = -11,
    MUSE_IMAGE_TIMEOUT = -12
};
#ifdef __cplusplus
}
#endif
