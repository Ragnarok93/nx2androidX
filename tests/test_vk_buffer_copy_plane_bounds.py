"""Validate actual Vulkan plane footprints and recoverable decoded-copy staging."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class BufferCopyPlaneBounds(unittest.TestCase):
    def test_transfer_block_sizes(self):
        src=(A/'gfx_vk_exec.c').read_text()
        a=src.index('static unsigned transfer_block_bytes(')
        fn=src[a:src.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include "gfx_vk_readback_span.h"
#include "gfx_vk_transfer_bounds.h"
typedef unsigned VkFormat,VkImageAspectFlags;
#define VK_FORMAT_R8G8B8A8_UNORM 37
#define VK_FORMAT_R8G8B8A8_SRGB 43
#define VK_FORMAT_B8G8R8A8_UNORM 44
#define VK_FORMAT_B8G8R8A8_SRGB 50
#define VK_FORMAT_D16_UNORM 124
#define VK_FORMAT_X8_D24_UNORM_PACK32 125
#define VK_FORMAT_D32_SFLOAT 126
#define VK_FORMAT_S8_UINT 127
#define VK_FORMAT_D24_UNORM_S8_UINT 129
#define VK_FORMAT_D32_SFLOAT_S8_UINT 130
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_ASPECT_DEPTH_BIT 2
#define VK_IMAGE_ASPECT_STENCIL_BIT 4
'''+fn+r'''
int main(void){
    assert(transfer_block_bytes(37,43,1,4)==4);
    assert(transfer_block_bytes(44,50,1,4)==4);
    assert(!transfer_block_bytes(37,50,1,4));
    assert(transfer_block_bytes(124,124,2,2)==2);
    assert(transfer_block_bytes(125,125,2,4)==4);
    assert(transfer_block_bytes(126,126,2,4)==4);
    assert(transfer_block_bytes(129,129,2,4)==4);
    assert(transfer_block_bytes(130,130,2,8)==4);
    assert(transfer_block_bytes(130,130,4,1)==1);
    assert(transfer_block_bytes(129,129,4,1)==1);
    assert(transfer_block_bytes(127,127,4,1)==1);
    assert(!transfer_block_bytes(124,124,4,2));
    assert(!transfer_block_bytes(130,130,6,8));
    uint32_t row,height;
    unsigned block=transfer_block_bytes(130,130,2,8);
    assert(dm_transfer_pitch(7,1,1,8,64,256,&row,&height));
    assert(row==8&&height==4);
    assert(dm_readback_span(7,3,1,2,row,height,1,1,block)==220);
    assert(dm_readback_span(7,3,1,2,row,height,1,1,1)==55);
    assert(dm_readback_span(64,64,1,1,0,0,1,1,transfer_block_bytes(37,43,1,4))==16384);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_decoded_staging_failure_does_not_record_copy(self):
        src=(A/'gfx_vk_exec.c').read_text()
        body=src.split('static void copy_b2t(',1)[1].split('\n}',1)[0]
        a=body.index('        uint8_t *pixels = vk_scratch_try(')
        part=body[a:body.index('        for (uint32_t z',a)]
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <assert.h>
typedef unsigned VkBuffer;
typedef uint64_t VkDeviceSize;
static unsigned fail,freed,recorded;
static uint8_t scratch[64];
static void release(void *p){free(p);freed++;}
#define free(p) release(p)
#define VKRED_ONCE(...) ((void)0)
static void *vk_scratch_try(size_t n,unsigned align,VkBuffer *b,VkDeviceSize *o){
    assert(n==64&&align==16);if(fail)return NULL;*b=1;*o=0;return scratch;
}
static void upload(void){
    uint8_t stripe[16],*blocks=fail==2?stripe:malloc(16);assert(blocks);
    VkBuffer b=0;struct {VkDeviceSize bufferOffset;} r={0};
    size_t decoded=64,depth=1;
'''+part+r'''
    assert(pixels==scratch&&b==1&&r.bufferOffset==0);
    free(blocks);recorded++;
}
int main(void){
    fail=1;upload();assert(freed==1&&!recorded);
    fail=2;upload();assert(freed==1&&!recorded);
    fail=0;upload();assert(freed==2&&recorded==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

class CompressedStripes(unittest.TestCase):
    def test_padded_multislice_without_padding_reads(self):
        src=(A/'gfx_vk_exec.c').read_text()
        body=src.split('static void copy_b2t(',1)[1].split('\n}',1)[0]
        part=body[body.index('        static _Thread_local uint8_t stripe'):body.index('        r.bufferRowLength = 0;')]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#define VKRED_ONCE(...) abort()
enum { width=4095, height=19, depth=2, tight_row=16384, decoded=width*height };
static size_t pitch=tight_row+128,slice=(tight_row+128)*5+64;
static uint8_t output[decoded*depth];
static struct fmt { unsigned bpb,dbpp; } fmt={16,1},*f=&fmt;
static struct {uint64_t src;} input={32},*c=&input;
static void vk_ubd_read(uint64_t a,size_t n,uint8_t *p){
    a-=32;assert(n==tight_row&&a/slice<2&&!(a%slice%pitch));
    memset(p,1+a/slice*5+a%slice/pitch,n);
}
static void vk_bc_decode(struct fmt *format,uint8_t *p,size_t stride,unsigned w,unsigned h,unsigned z,uint8_t *dst){
    assert(format==f&&stride==tight_row&&w==width&&z==1&&h<=16);
    for(unsigned i=0;i<h;i++)memset(dst+i*w,p[(i/4)*stride],w);
}
static void *vk_scratch_try(size_t n,int align,int *b,size_t *offset){
    assert(n==sizeof output&&align==16&&b&&offset);return output;
}
static void upload(void){
    int b;struct {size_t bufferOffset;} r;
'''+part+r'''
}
int main(void){
    upload();
    for(size_t i=0;i<sizeof output;i++)
        assert(output[i]==1+i/decoded*5+i%decoded/width/4);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
