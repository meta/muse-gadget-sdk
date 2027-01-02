"""Check the target TLS allocator's routing, calloc contract and failure policy."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which('cc'), 'C compiler required')
class TlsMemoryTests(unittest.TestCase):
    def test_large_tls_allocations_preserve_internal_heap(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / 'mm.h').write_text('''
#include <stddef.h>
#include <stdint.h>
#define MM_FLAG_HEAP_PSRAM_0 1
#define MM_FLAG_ALIGN_CACHE 64
#define MM_FLAG_PROP_ZERO 128
void *kmalloc(size_t size, uint32_t flags);
''')
            (work / 'test.c').write_text(r'''
#include "muse_tls_memory.h"
#include "mm.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
static unsigned calls;
static int fail;
void *kmalloc(size_t size, uint32_t flags)
{
    calls++;
    assert(flags == (MM_FLAG_HEAP_PSRAM_0 | MM_FLAG_ALIGN_CACHE | MM_FLAG_PROP_ZERO));
    return fail ? NULL : calloc(1, size);
}
int main(void)
{
    const size_t sizes[] = {1, 4095, 4096, 16384, 32768};
    for (unsigned i=0; i<sizeof(sizes)/sizeof(sizes[0]); i++) {
        unsigned before=calls;
        unsigned char *p=muse_tls_calloc(1, sizes[i]);
        assert(p && calls==before+(sizes[i]>=4096));
        for(size_t j=0;j<sizes[i];j++) assert(p[j]==0);
        free(p);
    }
    unsigned before=calls;
    void *p=muse_tls_calloc(2048, 2);
    assert(p && calls==before+1); free(p);
    assert(!muse_tls_calloc(SIZE_MAX,2));
    assert(!muse_tls_calloc(0,1) && !muse_tls_calloc(1,0));
    assert(calls==before+1);
    fail=1;
    assert(!muse_tls_calloc(1,16384));
    assert(calls==before+2); /* Never consume OCRAM after PSRAM exhaustion. */
    return 0;
}
''')
            subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror',
                            '-I', str(work), '-I', str(ROOT / 'port'),
                            str(ROOT / 'port/muse_tls_memory.c'), str(work / 'test.c'),
                            '-o', str(work / 'test')], check=True)
            subprocess.run([str(work / 'test')], check=True)


if __name__ == '__main__':
    unittest.main()
