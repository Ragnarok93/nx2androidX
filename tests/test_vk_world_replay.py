"""Run Android's shader transform and submit-time buffer handling on the host."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ANDROID = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class WorldReplay(unittest.TestCase):
    def test_host(self):
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'world'
            subprocess.run(['cc', '-std=gnu11', '-O2', '-pthread', '-Wall', '-Werror',
                            '-I', ANDROID, '-x', 'c', '-', '-o', exe],
                           text=True, input=SOURCE, check=True)
            subprocess.run([exe], check=True)


SOURCE = r"""
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include "gfx_vk_world_precision.h"
#define VKLOG(...) ((void)0)
typedef uint64_t VkBuffer, VkDeviceSize;
typedef struct { int flags, zero_copy, has_inner; } vkpool_t;
typedef struct { unsigned op, size; } op_hdr;
typedef struct { int stage,index; uint64_t addr,size; } p_bind_buf;
enum { OP_CALL, OP_JUMP, OP_TRACE_WAIT_SYNC, OP_TRACE_WAIT_EVENT, OP_BIND_UBO };
static struct { struct { struct { unsigned minUniformBufferOffsetAlignment; } limits; } props; } V;
static pthread_rwlock_t g_pool_mu=PTHREAD_RWLOCK_INITIALIZER;
static vkpool_t pool={0x22,1,0};
static unsigned gen=100,pending,allocs;
static unsigned char data[8192] __attribute__((aligned(4096))), scratch[4096];
static vkpool_t *pool_lookup_locked(uint64_t a,uint64_t n,int *cross) {
    return a>=(uintptr_t)data && a+n<=(uintptr_t)data+sizeof data ? &pool : NULL;
}
static unsigned vk_pool_gen(void) { return gen; }
static int vk_gpu_pending(uint64_t a,uint64_t n) { return pending; }
static void *vk_scratch(uint64_t n,uint64_t align,VkBuffer *buf,VkDeviceSize *off) {
    assert(n<=sizeof scratch); *buf=++allocs; *off=0; return scratch;
}
#include "gfx_vk_submit_uniforms.inc"
int main(void) {
    assert(vk_world_shader(1,UINT64_C(0x3d63fd0962f02eb6)));
    assert(vk_world_shader(0,UINT64_C(0xd623b1591810eab0)));
    assert(!vk_world_shader(1,UINT64_C(0xd623b1591810eab0)));
    assert(!vk_world_shader(0,0));
    uint32_t w[]={0x07230203,0x10000,0,16,0,
        3<<16|71,5,42, 3<<16|22,1,32,
        5<<16|133,1,5,2,3, 5<<16|129,1,6,5,4,
        8<<16|12,1,7,8,50,2,3,4};
    unsigned n=sizeof w/4,out=0;
    uint32_t *r=vk_world_precise(w,n,&out);
    assert(r && out==n+3 && r[9]==6 && r[10]==42);
    assert(!memcmp(w,r,8*4) && !memcmp(w+8,r+11,(n-8)*4));
    assert(!vk_world_precise(r,out,&n));
    free(r);
    assert(!vk_world_precise(w,n-1,&out));
    struct { uint64_t h; op_hdr hd; p_bind_buf u; } job={0,{OP_BIND_UBO,32},{0,2,(uintptr_t)data+4032,128}};
    uint64_t a=job.u.addr,buf,off;
    setenv("DM_GAME_ID","01007EF00011E000",1);
    unsetenv("DM_VK_SUBMIT_UNIFORMS");
    #define CAP() vk_su_capture(&job.h,1,sizeof job-8)
    #define BIND() vk_su_bind(a,128,1,&buf,&off)
    memset(data,19,sizeof data);
    su_batch *b=CAP(); assert(b && b->used==128);
    memset(data,72,sizeof data);
    vk_su_use(b);
    uint32_t val;
    assert(vk_su_word(a,128,4,&val) && val==0x13131313);
    assert(!vk_su_word(a,128,125,&val));
    assert(BIND() && scratch[0]==19 && scratch[127]==19 && b->changed==1);
    assert(BIND() && allocs==1);
    assert(vk_su_bind(a,128,2,&buf,&off) && allocs==2);
    pending=1; assert(!BIND()); pending=0;
    gen++; assert(!BIND());
    vk_su_use(NULL);
    pool.flags=1; assert(!CAP());
    pool.flags=0x102; assert(!CAP());
    pool.flags=0x22;
    job.hd.op=OP_TRACE_WAIT_EVENT; assert(!CAP());
    job.hd.op=OP_BIND_UBO; job.u.size=4097; assert(!CAP());
    job.u.size=128;
    void *jobs[4];
    for(int i=0;i<4;i++) { jobs[i]=CAP(); assert(jobs[i]); }
    assert(!CAP());
    for(int i=0;i<4;i++) su_drop(jobs[i]);
    vk_su_use(CAP()); assert(BIND() && scratch[0]==72);
    su_write(a+127,1); assert(!BIND() && !CAP());
    vk_su_use(NULL); assert(!su_live);
}
"""
