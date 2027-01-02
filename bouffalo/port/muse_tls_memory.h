#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Returned storage is compatible with the SDK's ordinary free(). */
void *muse_tls_calloc(size_t count, size_t size);
#ifdef __cplusplus
}
#endif
