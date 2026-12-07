"""Storage buffer ranges and write tracking must never wrap past a pool chunk."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class StorageRange(unittest.TestCase):
    def test_guest_storage_ranges(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start=source.index('            if (p) { buf = p->buf; off = a - p->lo;', source.index('case RK_SBUF: case RK_UBO_PTR: case RK_SBUF_UBO: {'))
        end=source.index('            break; }',start)
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
typedef uint64_t VkBuffer,VkDeviceSize;
typedef struct {uint64_t lo,hi,end,boff; VkBuffer buf;} vkpool_t;
typedef struct {VkBuffer buffer; VkDeviceSize offset,range;} VkDescriptorBufferInfo;
static struct {struct {struct {uint64_t minStorageBufferOffsetAlignment,maxStorageBufferRange;} limits;} props;} V={{{256,128ull<<20}}};
enum {SB_ALIGN=256,RK_UBO_PTR=2};
#define VKRED_ONCE(...) ((void)0)
static uint64_t wrote_addr,wrote_size;
static unsigned crossings,writes,write_flag,spv_writes;
typedef struct {int unused;} vkshader_t;
static int shader_wmem(vkshader_t *s){(void)s;return spv_writes;}
static void vk_cross(int kind,uint64_t a,uint64_t n,const vkpool_t *p){assert(kind==1&&a>=p->lo&&n>p->hi-a);crossings++;}
void vk_gpu_wrote(uint64_t a,uint64_t n){wrote_addr=a;wrote_size=n;writes++;}
static VkBuffer vk_zero_buffer(void){return 99;}
static VkDescriptorBufferInfo bind(vkpool_t *p,uint64_t a,uint64_t n,int st,int kind){
    struct {int kind;unsigned flags;} value={kind,write_flag},*b=&value;
    vkshader_t shader={0},*s=&shader;
    VkDescriptorBufferInfo bi[1];int nw=0;VkBuffer buf;VkDeviceSize off;
''' + source[start:end] + r'''
    return bi[0];
}
int main(void){
    vkpool_t p={4096,8192,12288,512,42};
    VkDescriptorBufferInfo d=bind(&p,4353,UINT64_MAX,5,0);
    assert(d.buffer==42&&d.offset==768&&d.range==3840);
    assert(crossings==1&&writes==1&&wrote_addr==4353&&wrote_size==3839);
    d=bind(&p,4353,3839,5,0);assert(d.range==3840&&crossings==1&&writes==2);
    d=bind(&p,4353,3840,5,0);assert(d.range==3840&&crossings==2&&writes==3);
    d=bind(&p,4353,0,5,0);assert(d.range==3840&&crossings==2&&writes==4);
    d=bind(&p,4353,16,5,RK_UBO_PTR);assert(d.range==17&&writes==4);
    d=bind(&p,8191,UINT64_MAX,0,0);assert(d.range==256&&crossings==3&&writes==4);
    p.end=p.hi;d=bind(&p,4353,UINT64_MAX,5,0);assert(d.range==3840&&crossings==3&&writes==5);
    d=bind(NULL,0,UINT64_MAX,5,0);assert(d.buffer==99&&d.range==65536&&writes==5);
    for(int stage=0;stage<6;stage++) for(int kind=0;kind<3;kind++)
    for(write_flag=0;write_flag<8;write_flag++) for(spv_writes=0;spv_writes<2;spv_writes++){
        writes=0;
        d=bind(&p,4353,16,stage,kind);
        assert(d.buffer==42&&d.range==17);
        unsigned expected=!!(write_flag&4)||(kind!=RK_UBO_PTR&&(stage==5||spv_writes));
        assert(writes==expected);
        if(expected)assert(wrote_addr==4353&&wrote_size==16);
    }
    puts("storage range and 288 graphics/compute writer combinations PASS");
    uint64_t lim=V.props.limits.maxStorageBufferRange;
    p=(vkpool_t){4096,4096+(256ull<<20),4096+(256ull<<20),512,42};
    d=bind(&p,4353,0,5,0);
    assert(d.range==lim&&d.offset==768&&wrote_addr==4353&&wrote_size==lim-1);
    for(unsigned off=0;off<256;off++)for(unsigned k=0;k<4;k++){
        uint64_t a=4096+off,n=k==0?0:k==1?lim:k==2?lim-off:64;
        uint64_t avail=p.hi-a,want=n&&n<avail?n:avail;
        if(want>lim-off)want=lim-off;
        d=bind(&p,a,n,5,0);assert(d.range==want+off&&wrote_size==want&&wrote_addr==a);
    }
    d=bind(&p,p.hi-1,0,5,0);assert(d.range==256&&wrote_size==1);
    puts("1024 device range and alignment cases PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
