"""Run Android's shader transform and submit-time buffer handling on the host."""
from pathlib import Path
import shutil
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
static unsigned char data[65536*6] __attribute__((aligned(4096))), scratch[65536];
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
    // Same slot, different draws. The copy shader also reads HDR, RGBA8
    // and A2B10G10R10. The two reduction shaders also read packed HDR.
    // Rewriting even one of these modules strips the other inputs' G/B.
    const uint64_t mixed[]={
        UINT64_C(0xecb4242efaf4042b), UINT64_C(0xaa015823b84bfc4e),
        UINT64_C(0x55b3021534e4835b)
    };
    for (unsigned j=0;j<sizeof mixed/sizeof *mixed;j++) {
        assert(!vk_world_shader(1,mixed[j]));
        assert(!vk_world_cascade(1,mixed[j]));
    }
    assert(vk_world_shader(1,UINT64_C(0xc34ca151275add16))==1);
    assert(vk_world_cascade(1,UINT64_C(0x7a8bb7784aec9536))==1);
    assert(vk_world_cascade(1,UINT64_C(0x34b0403373974c95))==6);
    assert(vk_world_cascade(5,UINT64_C(0x182564512706efcd))==4);
    assert(!vk_world_cascade(0,UINT64_C(0x182564512706efcd)));
    assert(vk_world_shader(1,UINT64_C(0x3d63fd0962f02eb6))==3);
    assert(vk_world_shader(1,UINT64_C(0x34b0403373974c95))==2);
    assert(!vk_world_shader(1,UINT64_C(0xc7929b0aa32a66c1)));
    uint32_t w[]={0x07230203,0x10000,0,16,0,
        4<<16|71,5,33,3, 3<<16|22,1,32,4<<16|23,2,1,4,
        5<<16|54,3,4,0,6,4<<16|61,7,8,5,
        7<<16|88,2,9,8,10,2,11};
    unsigned n=sizeof w/4,out=0;
    uint32_t *r=vk_world_r16(w,n,3,&out);
    assert(r && out==n+54 && r[3]==27 && r[out-5]==9);
    free(r);
    assert(!vk_world_r16(w,n,4,&out));
    assert(!vk_world_r16(w,n-1,3,&out));
    w[n-7]=7<<16|96; // a gather needs a different decoder
    assert(!vk_world_r16(w,n,3,&out));
    for (unsigned i=0;i<=65535;i++) {
        float lo=(i&255)/255.f, hi=(i>>8)/255.f;
        float value=lo+(hi-lo)*(256.f/257.f);
        assert((unsigned)(value*65535.f+0.5f)==i);
    }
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
    pool.flags=0x24;
    vk_su_use(CAP()); memset(data,42,sizeof data);
    assert(BIND() && scratch[0]==72);
    vk_su_use(NULL);
    memset(data,72,sizeof data);
    pool.flags=0x124; assert(!CAP());
    pool.flags=0x22;
    job.hd.op=OP_TRACE_WAIT_EVENT; assert(!CAP());
    job.hd.op=OP_BIND_UBO; job.u.size=4097; assert(!CAP());
    // Large vertex windows must retain their tail as well as their header.
    job.u.size=65536;
    job.u.stage=1; assert(!CAP()); job.u.stage=0;
    b=CAP(); assert(b && b->used==65536);
    vk_su_use(b);
    data[4032+65535]=21;
    assert(vk_su_bind(a,65536,9,&buf,&off) && scratch[65535]==72);
    assert(vk_su_word(a,65536,65532,&val) && val==0x48484848);
    assert(!vk_su_word(a,65536,65533,&val));
    pending=1; assert(!vk_su_bind(a,65536,9,&buf,&off)); pending=0;
    vk_su_use(NULL);
    job.u.size=128;
    void *jobs[4];
    for(int i=0;i<4;i++) { jobs[i]=CAP(); assert(jobs[i]); }
    assert(!CAP());
    for(int i=0;i<4;i++) su_drop(jobs[i]);
    vk_su_use(CAP()); assert(BIND() && scratch[0]==72);
    su_write(a+127,1); assert(!BIND() && !CAP());
    vk_su_use(NULL); assert(!su_live);
    // Guest address folds at 4 GiB. Both partial endpoint words and
    // the complete middle word are covered, but no neighboring pages.
    memset(su_dirty,0,sizeof su_dirty);
    uint64_t start=(UINT64_C(1)<<32)-33*4096;
    su_write(start+4095,67*4096+2);
    for(int i=-1;i<=69;i++)
        assert(su_written(start+i*4096,1)==(i>=0 && i<=68));
    memset(su_dirty,0,sizeof su_dirty);
    // A spare reused for a different binding cannot expose an old slot,
    // buffer or offset, even when the scratch epoch has not changed.
    su_batch *prior=CAP(); assert(prior); vk_su_use(prior); assert(BIND());
    vk_su_use(NULL);
    job.u.addr=a+256;
    su_batch *next=CAP(); assert(next==prior);
    vk_su_use(next);
    assert(!BIND());
    unsigned before=allocs;
    assert(vk_su_bind(a+256,128,1,&buf,&off) && allocs==before+1);
    vk_su_use(NULL); assert(!su_live);
}
"""

# Exercise real assembled SPIR-V, including OpImage -> OpImageFetch.
ASSEMBLY = """
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %out Location 0
OpDecorate %tex DescriptorSet 1
OpDecorate %tex Binding 3
%void = OpTypeVoid
%func = OpTypeFunction %void
%float = OpTypeFloat 32
%int = OpTypeInt 32 1
%uv = OpTypeVector %float 2
%coord = OpTypeVector %int 2
%color = OpTypeVector %float 4
%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%combined = OpTypeSampledImage %image
%ptr = OpTypePointer UniformConstant %combined
%output = OpTypePointer Output %color
%tex = OpVariable %ptr UniformConstant
%out = OpVariable %output Output
%zero = OpConstant %float 0
%level = OpConstant %int 0
%p = OpConstantNull %uv
%ip = OpConstantNull %coord
%main = OpFunction %void None %func
%entry = OpLabel
%s = OpLoad %combined %tex
%a = OpImageSampleExplicitLod %color %s %p Lod %zero
%im = OpImage %image %s
%b = OpImageFetch %color %im %ip Lod %level
%result = OpFAdd %color %a %b
OpStore %out %result
OpReturn
OpFunctionEnd
"""


class FilterValidation(unittest.TestCase):
    def test_interpolation(self):
        for a, b in [(0, 65535), (255, 256), (53247, 53772), (54000, 49151)]:
            for f in range(257):
                t = f / 256
                lo = (1-t)*(a & 255) + t*(b & 255)
                hi = (1-t)*(a >> 8) + t*(b >> 8)
                self.assertAlmostEqual((lo + 256*hi)/65535, ((1-t)*a + t*b)/65535)

    @unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'SPIR-V tools')
    def test_vulkan_modules(self):
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'decode'
            subprocess.run(['cc', '-std=c11', '-I', ANDROID, '-x','c','-', '-o', exe],
                           text=True, check=True, input=r"""
#include <stdio.h>
#include "gfx_vk_world_precision.h"
int main(void) {
    uint32_t w[4096],n=fread(w,4,4096,stdin),len=0;
    uint32_t *r=vk_world_r16(w,n,3,&len);
    if (!r || len!=n+96) return 1;
    fwrite(r,4,len,stdout); free(r);
}
""")
            for code in [ASSEMBLY, ASSEMBLY.replace('2D 0 0', '2D 0 1')
                         .replace('Vector %float 2', 'Vector %float 3')
                         .replace('Vector %int 2', 'Vector %int 3')]:
                # Some SPIRV-Tools releases require a named input file.
                assembly = Path(td) / 'world.spvasm'
                module = Path(td) / 'world.spv'
                assembly.write_text(code, encoding='utf-8')
                subprocess.run(['spirv-as','--target-env','vulkan1.1',assembly,'-o',module], check=True)
                result = subprocess.check_output([exe], input=module.read_bytes())
                module.write_bytes(result)
                subprocess.run(['spirv-val','--target-env','vulkan1.1',module], check=True)
