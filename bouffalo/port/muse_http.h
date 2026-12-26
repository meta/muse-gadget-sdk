#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int muse_https_json(const char *url, const char *method, const char *token, const char *body,
                    char **response, int *http_status);
int muse_post_json(const char *url, const char *body, char **response, int *status, uint32_t epoch);
int muse_download_tts_audio(const char *url, uint8_t **data, size_t *length, uint32_t epoch);
#ifdef __cplusplus
}
#endif
