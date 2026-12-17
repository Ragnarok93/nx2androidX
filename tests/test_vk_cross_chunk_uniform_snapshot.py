"""Cross-chunk UBO snapshots must not survive pool remaps or wrap addresses."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]

class CrossChunkUniformSnapshot(unittest.TestCase):
    def test_pool_generation_and_overflow(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a=source.index('static int cbuf_desc(')
        fn=source[a:source.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkBuffer,VkDeviceSize;
typedef struct {int reg;} dmsv_bind;typedef struct {dmsv_bind *b;uint16_t cbuf_extent[96];} vkshader_t;
typedef struct {uint64_t addr,size;} p_bind_buf;
typedef struct {uint64_t lo,hi,end,boff;VkBuffer buf;} vkpool_t;
typedef struct {VkBuffer buffer;VkDeviceSize offset,range;} VkDescriptorBufferInfo;
static struct {p_bind_buf ubo[6][16];} S;
static struct {struct {struct {uint64_t minUniformBufferOffsetAlignment;} limits;} props;} V={{{16}}};
static uint64_t g_set_epoch=1,g_ubd_gen=1;static int g_var_now;
static vkpool_t pool={4096,8192,12288,0,42};static uint32_t pool_gen=1;
static unsigned copies;static uint8_t scratch[8][65536],payload=1;
static uint32_t vk_pool_gen(void){return pool_gen;}
static vkpool_t *vk_pool_of(uint64_t a,uint64_t n){assert(n==1);return a>=pool.lo&&a<pool.hi?&pool:NULL;}
static VkBuffer vk_zero_buffer(void){return 99;}
static void *vk_scratch(uint64_t n,uint64_t al,VkBuffer *b,VkDeviceSize *o){assert(n<=65536&&al==16&&copies<8);*b=100+copies;*o=0;return scratch[copies++];}
static void vk_ubd_read(uint64_t a,uint64_t n,uint8_t *d){assert(a<=UINT64_MAX-n);memset(d,payload,n);}
static void vk_cross(int k,uint64_t a,uint64_t n,vkpool_t *p){assert(k==0&&a+n<=p->end);}
static void ubo_log(const vkshader_t *s,int st,int reg,uint64_t a,uint64_t n){(void)s;(void)st;(void)reg;(void)a;(void)n;}
static int shadow;
static int vk_ubd_shadow(uint64_t a,uint64_t n,VkBuffer *b,VkDeviceSize *o){
    (void)a;assert(n);if(!shadow)return 0;
    *b=151;*o=64;return 1;
}
#define VKRED_ONCE(...) ((void)0)
'''+fn+r'''
int main(int argc,char **argv){
 (void)argv;(void)vk_pool_gen;dmsv_bind b={0};vkshader_t s={.b=&b};VkDescriptorBufferInfo d;
 if(argc>1){
    pool=(vkpool_t){UINT64_MAX-4095,UINT64_MAX-1023,UINT64_MAX,0,42};
    S.ubo[0][0]=(p_bind_buf){UINT64_MAX-2047,4096};
    assert(cbuf_desc(0,&s,&b,&d)==2&&d.range==1024&&!copies);
    puts("wrapped cross-chunk request rejected PASS");return 0;
 }
 S.ubo[0][0]=(p_bind_buf){8176,64};
 assert(cbuf_desc(0,&s,&b,&d)==1&&d.buffer==100&&scratch[0][0]==1&&copies==1);
 assert(cbuf_desc(0,&s,&b,&d)==1&&d.buffer==100&&copies==1);
 pool_gen++;payload=2;
 assert(cbuf_desc(0,&s,&b,&d)==1&&d.buffer==101&&scratch[1][0]==2&&copies==2);
 assert(cbuf_desc(0,&s,&b,&d)==1&&d.buffer==101&&copies==2);
 g_ubd_gen++;payload=3;
 assert(cbuf_desc(0,&s,&b,&d)==1&&d.buffer==102&&scratch[2][0]==3&&copies==3);
 g_set_epoch++;payload=4;
 assert(cbuf_desc(0,&s,&b,&d)==1&&d.buffer==103&&scratch[3][0]==4&&copies==4);
 puts("cross-chunk pool generation invalidation and cache reuse PASS");
 pool.hi=pool.end=4096+131072;
 s.cbuf_extent[0]=1536;
 for(int stage=0;stage<=2;stage++){
    S.ubo[stage][0]=(p_bind_buf){4096,65536};
    shadow=1;
    assert(cbuf_desc(stage,&s,&b,&d)==1 && d.buffer==151 && d.offset==64);
    assert(d.range==(stage==2?65536u:1536u));
    shadow=0;
    assert(cbuf_desc(stage,&s,&b,&d)==2 && d.range==65536 && d.buffer==42);
 }
 shadow=1;
 S.ubo[1][0].size=1024;
 assert(cbuf_desc(1,&s,&b,&d)==1 && d.range==1024);
 S.ubo[1][0].size=65536;
 S.ubo[1][0].addr+=4;
 assert(cbuf_desc(1,&s,&b,&d)==1 && d.range==65536);
 S.ubo[1][0].addr-=4;
 s.cbuf_extent[0]=0;
 assert(cbuf_desc(1,&s,&b,&d)==1 && d.range==65536);
 puts("only proven static graphics uniform shadows shrink PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            for args in ([],['overflow']):
                subprocess.run([str(exe),*args],check=True,timeout=5)
