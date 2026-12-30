#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int muse_https_json(const char *url, const char *method, const char *token, const char *body,
                    char **response, int *http_status);
int muse_post_json(const char *url, const char *body, char **response, int *status, uint32_t epoch);
bool muse_media_https_url(const char *url);
bool muse_media_same_origin(const char *a, const char *b);
int muse_download_tts_audio(const char *url, const char *origin, uint8_t **data,
                            size_t *length, uint32_t epoch);
#ifdef __cplusplus
}
#endif
