"""Exercise the actual NVN buffer constructor with synthetic pools."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class BufferBounds(unittest.TestCase):
    def test_constructor_preserves_oversized_metadata_but_rejects_bad_addresses(self):
        src = (ROOT / 'nxnative/dm/gfx/nvn/hle_nvn.c').read_text()
        start = src.index('NVN(nvnBufferInitialize,')
        end = src.index('\n}', start) + 2
        fixture = r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdatomic.h>
#define __ANDROID__ 1
#define NVN(name, ret, ...) ret name(__VA_ARGS__)
#define MAGIC(a,b,c,d) 123u
#define LOG(...) ((void)0)
#define OLOG(...) ((void)0)
typedef struct { unsigned magic; int flags; unsigned char *mem; uint64_t size; } pool_t;
typedef struct { void *dev; const pool_t *pool; int64_t off; uint64_t size; } buf_builder_t;
typedef struct { uint32_t magic; const pool_t *pool; int64_t off; uint64_t size; } buf_t;
typedef buf_builder_t NVNbufferBuilder;
typedef buf_t NVNbuffer;
typedef int NVNboolean;
static unsigned backtraces;
static void dm_backtrace(uint64_t fp) { (void)fp; ++backtraces; }
'''
        cases = r'''
int main(void) {
    unsigned char backing[0x24000];
    pool_t pool={123,0,backing,sizeof backing};
    buf_builder_t b={0,&pool,0,0x40000};
    buf_t out={0};
    /* Metadata only: do not access beyond the declared pool. */
    assert(nvnBufferInitialize(&out,&b));
    assert(out.pool==&pool && out.off==0 && out.size==0x40000);
    assert(backtraces==1); // accepted oversized metadata gets a bounded origin trace too
    for (unsigned i=0;i<20;i++) assert(nvnBufferInitialize(&out,&b));
    assert(backtraces==8);
    out.magic=0;
    b.off=-1; b.size=1;
    assert(!nvnBufferInitialize(&out,&b));
    assert(!out.magic);
    b.off=1; b.size=UINT64_MAX;
    assert(!nvnBufferInitialize(&out,&b));
    b.off=0x24001; b.size=0;
    assert(!nvnBufferInitialize(&out,&b));
    b.off=0x24000; b.size=1;
    assert(!nvnBufferInitialize(&out,&b));
    b.off=0x20000; b.size=0x4000;
    assert(nvnBufferInitialize(&out,&b));
    assert(out.pool==&pool && out.off==b.off && out.size==b.size);
    b.off=0; b.size=pool.size;
    assert(nvnBufferInitialize(&out,&b));
    b.off=0x24000; b.size=0;
    assert(nvnBufferInitialize(&out,&b));
    b.off=0; b.size=UINT64_MAX-(uintptr_t)backing+1;
    assert(!nvnBufferInitialize(&out,&b));
    b.pool=0;
    assert(!nvnBufferInitialize(&out,&b));
    b.pool=&pool; pool.mem=0;
    assert(!nvnBufferInitialize(&out,&b));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(fixture + src[start:end] + cases)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-function', '-fsanitize=undefined', str(p),
                            '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
