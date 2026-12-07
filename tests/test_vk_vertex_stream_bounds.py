"""Invalid vertex stream indices and large draw extents must not wrap or index host arrays."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
class VertexStreamBounds(unittest.TestCase):
    def test_vertex_consumers(self):
        src=(ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a=src.index('    // vertex input: every location the vertex shader reads')
        pipeline=src[a:src.index('    // attachments and blending',a)]
        a=src.index('static void vbuf_bound(')
        bounds=src[a:src.index('\n}',a)+2]
        stride=next(line for line in src.splitlines() if 'vsh && loc < 16 && !st' in line)
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t VkBuffer,VkDeviceSize,VkCommandBuffer;
typedef unsigned VkFormat;
enum {VK_FORMAT_UNDEFINED,VK_FORMAT_R32G32B32A32_SINT,VK_FORMAT_R32G32B32A32_UINT,VK_FORMAT_R32G32B32A32_SFLOAT};
typedef struct {uint32_t fmt:8,offset:19,stream:5;} va_st;
typedef struct {uint64_t key;uint32_t local[3];} vkshader_t;
static struct {vkshader_t *sh[3];uint32_t vattr[16];struct {uint32_t stride,divisor;} vstream[16];struct {uint64_t address,size;} vbuf[16];} S;
typedef struct {unsigned nattr,nbind;struct {uint32_t loc,binding,fmt,offset;} attr[16];struct {uint32_t stream,stride,rate,divisor;} bind[17];} pkey;
static unsigned g_vbound=1,g_var_now,g_vbound_n,allocs,binds,oversize;
static struct {VkBuffer vb[16];VkDeviceSize vo[16];} g_bc;
static uint8_t data[64];static uint64_t allocated;
static int dbg_draw(void){return 0;}
static VkFormat vertex_format(int f,int i,int s){(void)i;(void)s;return f?4:0;}
static uint32_t vfmt_bytes(VkFormat f){(void)f;return 4;}
static void log_ignore(const char *fmt,...){(void)fmt;}
#define VKLOG(...) log_ignore(__VA_ARGS__)
#define VKRED_ONCE(n,...) ((void)++oversize)
static uint8_t *vk_scratch(uint64_t n,unsigned al,VkBuffer *b,VkDeviceSize *o){assert(n<=sizeof data&&al==16);++allocs;allocated=n;*b=3;*o=0;return data;}
static void vk_ubd_read(uint64_t a,uint64_t n,uint8_t *p){assert(a&&n<=sizeof data);memset(p,0xab,n);}
static void vkCmdBindVertexBuffers(VkCommandBuffer cb,unsigned s,unsigned n,VkBuffer *b,VkDeviceSize *o){assert(cb==1&&s<16&&n==1&&*b==3&&!*o);++binds;}
static pkey build(void){pkey k={0};
'''+pipeline+r'''
return k;}
'''+bounds+r'''
static unsigned feedback_stride(vkshader_t *vsh){uint32_t st=0;
'''+stride+r'''
return st;}
static void attr(unsigned loc,unsigned stream,unsigned fmt,unsigned offset){va_st a={fmt,offset,stream};memcpy(&S.vattr[loc],&a,4);}
int main(void){
    vkshader_t sh={.key=1,.local={3,0,0}};S.sh[0]=&sh;
    attr(0,31,1,0);attr(1,15,1,0);S.vbuf[15].address=1;S.vbuf[15].size=4;S.vstream[15].stride=4;
    pkey k=build();assert(k.nattr==2&&k.attr[0].binding==16&&k.attr[0].offset==16&&k.attr[1].binding==15&&k.nbind==2);
    assert(feedback_stride(&sh)==4);
    vbuf_bound(1,0,2,0,1);assert(allocs==1&&binds==1&&allocated==8&&data[3]==0xab&&data[4]==0);
    attr(0,31,0,0);k=build();assert(k.attr[0].binding==16&&k.attr[0].offset==0);
    S.vstream[15].divisor=1;
    vbuf_bound(1,0,1,UINT32_MAX,3);assert(allocs==1&&binds==1&&oversize==1);
    S.vstream[15].divisor=0;S.vstream[15].stride=UINT32_MAX;
    vbuf_bound(1,UINT32_MAX,UINT32_MAX,0,1);assert(allocs==1&&oversize==2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5,env={**os.environ,'DM_VK_VATTR_LOG':'1'})
