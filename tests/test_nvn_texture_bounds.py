"""Exercise texture constructor storage validation before resource publication."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class TextureBounds(unittest.TestCase):
    def test_invalid_storage_preserves_live_texture(self):
        src = (ROOT/'nxnative/dm/gfx/nvn/hle_nvn.c').read_text()
        start = src.index('NVN(nvnTextureInitialize,')
        marker = '    o->serial = nvn_new_serial(); mtl_tex_init(o);'
        end = src.index(marker, start) + len(marker)
        fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdatomic.h>
#include "nvn_pool_bounds.h"
#define __ANDROID__ 1
#define NVN(name, ret, ...) ret name(__VA_ARGS__)
#define MAGIC(a,b,c,d) 123u
#define LOG(...) ((void)0)
#define TX(t) ((tex_t *)(t))
#define NVN_TEXTURE_FLAGS_SPARSE 1
#define NVN_MEMORY_POOL_FLAGS_VIRTUAL 2
typedef struct { unsigned char *mem; uint64_t size; int flags; } pool_t;
typedef struct { uint64_t size,mip_end; unsigned flags,levels,layers; } nvn_texdesc;
typedef struct { uint64_t size,layer_size; unsigned layers; } nvn_texlayout;
typedef struct { nvn_texdesc d; pool_t *pool; int64_t off; int has_layout,set_swz,stencil,swz; unsigned char layout[8]; void *pkg_data; } tex_builder_t;
typedef struct { unsigned magic; uint64_t serial; nvn_texdesc d; nvn_texlayout L; pool_t *pool; int64_t off; int has_layout,has_pkg_data,set_swz,stencil,swz; unsigned char layout[8], *mem; } tex_t;
typedef tex_t NVNtexture;
typedef tex_builder_t NVNtextureBuilder;
typedef int NVNboolean;
static unsigned released, initialized;
static uint64_t nvn_new_serial(void) { return 2; }
static void nvn_tex_layout(const nvn_texdesc *d,nvn_texlayout *l) { l->size=l->layer_size=d->size;l->layers=d->layers?d->layers:1; }
static uint64_t nvn_tex_level_offset(const nvn_texdesc *d,unsigned levels) { assert(levels==(d->levels?d->levels:1));return d->mip_end; }
static void ft_del(uint64_t serial) { (void)serial; }
static void mtl_tex_release(tex_t *t) { (void)t; released++; }
static void mtl_tex_init(tex_t *t) { (void)t; initialized++; }
static void dm_backtrace(uint64_t fp) { (void)fp; }
'''
        cases = r'''
int main(void) {
    unsigned char backing[64]; pool_t pool={backing,sizeof backing,0};
    tex_builder_t b={.d={.size=32},.pool=&pool,.off=48};
    tex_t out={.magic=123,.serial=1,.mem=backing};
    assert(!nvnTextureInitialize(&out,&b));
    assert(out.serial==1 && out.mem==backing && !released && !initialized);
    b.off=-1; assert(!nvnTextureInitialize(&out,&b));
    b.off=16; b.d.size=UINT64_MAX; assert(!nvnTextureInitialize(&out,&b));
    assert(!released && !initialized);
    b.off=32; b.d.size=32; assert(nvnTextureInitialize(&out,&b));
    assert(out.serial==2 && out.mem==backing+32 && out.L.size==32 && released==1 && initialized==1);
    b.pool=0; b.off=0; assert(nvnTextureInitialize(&out,&b)); assert(!out.mem);
    pool.mem=0; b.pool=&pool; assert(nvnTextureInitialize(&out,&b)); assert(!out.mem);
    pool.mem=backing;b.off=16;b.d=(nvn_texdesc){.size=64,.mip_end=48,.flags=NVN_TEXTURE_FLAGS_SPARSE,.levels=3,.layers=1};
    assert(nvnTextureInitialize(&out,&b));assert(out.L.size==48&&out.L.layer_size==48&&out.d.flags==NVN_TEXTURE_FLAGS_SPARSE&&out.d.levels==3);
    unsigned old=initialized;b.d.mip_end=49;assert(!nvnTextureInitialize(&out,&b)&&initialized==old);
    b.d.mip_end=48;b.d.layers=2;assert(!nvnTextureInitialize(&out,&b));b.d.layers=1;
    pool.flags=NVN_MEMORY_POOL_FLAGS_VIRTUAL;assert(!nvnTextureInitialize(&out,&b));pool.flags=0;
    b.d.flags=0;assert(!nvnTextureInitialize(&out,&b));b.d.flags=NVN_TEXTURE_FLAGS_SPARSE;
    b.d.mip_end=0;assert(!nvnTextureInitialize(&out,&b));
    b.off=0;b.d.mip_end=48;assert(nvnTextureInitialize(&out,&b)&&out.L.size==64);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(fixture + src[start:end] + '\nreturn 1;\n}\n' + cases)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function',
                            '-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/gfx/nvn'),
                            str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
