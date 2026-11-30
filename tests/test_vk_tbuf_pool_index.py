"""Production pool-index integration: absent pools and >64 view retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"

class TexelPoolIndex(unittest.TestCase):
    def test_indexed_retirement(self):
        source=(ANDROID / "gfx_vk_tex.c").read_text()
        start=source.index('#include "gfx_vk_tbuf_index.h"')
        body=source[start:source.index("VkBufferView vk_tbuf_view(",start)]
        # The retirement wrapper and index are production code. Only the
        # Vulkan deferred-destroy endpoint is replaced with a handle ledger.
        code=r'''
#include <pthread.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef void *VkBufferView;
static unsigned retired;
static int seen[10000];
static void vk_defer_free_bview(VkBufferView v) {
    assert(!seen[(uintptr_t)v]++);
    retired++;
}
'''+body+r'''
static void insert(tbkey *k,void *v) {
    vk_tbuf_index_put(&g_tbuf_cache,&g_tbuf_index,k,v);
}
int main(void) {
    for(unsigned i=1;i<=4096;i++) {
        tbkey k={i*16,i,3,4};insert(&k,(void*)(uintptr_t)i);
    }
    for(unsigned i=0;i<100;i++)vk_tbuf_drop_pool(999999);
    assert(retired==0&&g_tbuf_cache.n==4096&&g_tbuf_index.n==4096);
    for(unsigned i=4097;i<=4297;i++) {
        tbkey k={i*16,5,3,4};insert(&k,(void*)(uintptr_t)i);
    }
    vk_tbuf_drop_pool(5);
    assert(retired==202&&seen[5]&&seen[4297]);
    vk_tbuf_drop_pool(5);assert(retired==202);
    tbkey other={6*16,6,3,4};
    assert(nvn_hm_get(&g_tbuf_cache,&other)==(void*)6);
    tbkey reused={5*16,50000,3,4};insert(&reused,(void*)5000);
    vk_tbuf_drop_pool(5);
    assert(nvn_hm_get(&g_tbuf_cache,&reused)==(void*)5000);
    vk_tbuf_drop_pool(50000);assert(retired==203);
    for(unsigned i=1;i<=4096;i++)vk_tbuf_drop_pool(i);
    assert(retired==4298&&!g_tbuf_cache.n&&!g_tbuf_index.n);
    free(g_tbuf_cache.keys);free(g_tbuf_cache.vals);
    free(g_tbuf_index.keys);free(g_tbuf_index.vals);
}
'''
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/"index.c";c.write_text(code);exe=c.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-pthread",
                            "-I",str(ANDROID),"-I",str(ROOT/"nxnative/dm/gfx/nvn"),
                            str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
