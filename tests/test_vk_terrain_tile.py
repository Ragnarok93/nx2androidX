"""An upload that waits for a queue must keep the height tile it recorded."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class TerrainTile(unittest.TestCase):
    def test_reuse_and_ordering(self):
        src = (Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_tex.c').read_text()
        i = src.index('static int linear_tile_snapshot(')
        fn = src[i:src.index('\n}',i)+2]
        core = (Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        i = core.index('int vk_tile_cpu_readable(')
        fn = core[i:core.index('\n}',i)+2] + '\n' + fn
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'tile'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-x','c','-','-o',exe],check=True,text=True,input=r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
enum { NVN_FORMAT_R16=6, NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET=64 };
typedef uint64_t VkBuffer,VkDeviceSize;
typedef struct { struct { int format,width,height,flags; } d; unsigned char *mem; } tex_t;
typedef struct {VkBuffer buf; int zero_copy,noncoherent,flags,has_inner;} vkpool_t;
static vkpool_t pool={7,1,0,0x22,0};
static unsigned char src[131072], copies[1048576];
static unsigned pending,update,fail,taken;
static uint64_t g_tex_frame=1;
static struct { uint64_t lo, hi, fence; } g_infl[1];
static int g_ninfl;
static uint64_t guest_memory_done(void){return 4;}
static vkpool_t *vk_pool_of(uint64_t a,size_t n){assert(a==(uintptr_t)src && n<=sizeof src);return &pool;}
static int vk_ubd_overlaps(uint64_t a,size_t n){assert(a && n);return update;}
static int vk_gpu_pending(uint64_t a,size_t n){assert(a && n);return pending;}
static void *vk_scratch_try(size_t n,int align,VkBuffer *b,VkDeviceSize *o){
    assert(align==16);
    if(fail)return NULL;
    assert(taken+n<=sizeof copies);*b=88;*o=taken;taken+=n;return copies+*o;
}
""" + fn + r"""
int main(void){
    tex_t tile={{6,256,256,64},src};
    VkBuffer b=7;VkDeviceSize o=32;
    #define SNAP() linear_tile_snapshot(&tile,sizeof src,&b,&o)
    #define DENY() assert(!SNAP() && b==7 && o==32)
    pending=1;DENY();pending=0;
    update=1;DENY();update=0;
    g_ninfl=1;g_infl[0].fence=5;
    g_infl[0].lo=(uintptr_t)src+sizeof src-1;
    g_infl[0].hi=g_infl[0].lo+1;
    DENY();
    assert(vk_tile_cpu_readable((uintptr_t)src,sizeof src-1));
    g_infl[0].fence=4;
    pool.flags=0x21;DENY();pool.flags=0x24;
    pool.has_inner=1;DENY();pool.has_inner=0;
    pool.noncoherent=1;DENY();pool.noncoherent=0;
    tile.d.format=37;DENY();tile.d.format=6;
    tile.d.flags=0x10;DENY();tile.d.flags=64;
    fail=1;DENY();fail=0;
    for(unsigned i=0;i<8;i++){
        memset(src,i+1,sizeof src);
        b=7;o=32;assert(SNAP() && b==88 && o==i*sizeof src);
    }
    memset(src,99,sizeof src);
    for(unsigned i=0;i<sizeof copies;i++)assert(copies[i]==1+i/sizeof src);
    b=7;o=32;DENY();
    ++g_tex_frame;taken=0;assert(SNAP() && copies[0]==99);
}
""")
            subprocess.run([exe],check=True)
