#include "muse_tls_memory.h"
#include "mm.h"
#include <stdint.h>
#include <stdlib.h>

void *muse_tls_calloc(size_t count, size_t size)
{
    if (!count || !size || count > SIZE_MAX / size)
        return NULL;
    size_t bytes = count * size;
    /* Large records/certificate storage already supports PSRAM through the
     * SDK allocator fallback. Select it explicitly so an enlarged OCRAM
     * heap does not silently move these buffers back into internal RAM. */
    if (bytes >= 4096)
        return kmalloc(bytes, MM_FLAG_HEAP_PSRAM_0 | MM_FLAG_ALIGN_CACHE | MM_FLAG_PROP_ZERO);
    return calloc(count, size);
}
