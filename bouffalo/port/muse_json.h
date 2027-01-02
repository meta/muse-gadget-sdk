#pragma once
#include <stdbool.h>
#include "cJSON.h"

#define MUSE_JSON_PRINT_MAX 8192U
#ifdef __cplusplus
extern "C" {
#endif
/* Preflight limits parser recursion to 32 nested containers. */
bool muse_json_depth_valid(const char *json);
/* Parse one complete NUL-terminated JSON document, allowing trailing whitespace. */
cJSON *muse_json_parse(const char *json);
/* Bounded serialization without heap-local realloc; caller frees the result. */
char *muse_json_print(const cJSON *value);
#ifdef __cplusplus
}
#endif
