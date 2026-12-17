"""Exercise the Android driver cache and draw recording paths with host stubs."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / "nxnative/dm/android"


class AndroidUpstream(unittest.TestCase):
    def run_c(self, code):
        with tempfile.TemporaryDirectory() as directory:
            exe = Path(directory) / "case"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=undefined", "-fno-sanitize-recover=all",
                            "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], cwd=directory, check=True, timeout=10)

    def test_custom_cache(self):
        src = (SRC / "gfx_vk_core.c").read_text()
        i = src.index("static void mesa_driver_cache(")
        self.run_c(r"""
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
""" + src[i:src.index("\n}", i)+2] + r"""
int main(void) {
    char path[1024];assert(getcwd(path,sizeof path));
    const char *names[]={"MESA_SHADER_CACHE_DIR","MESA_GLSL_CACHE_DIR","XDG_CACHE_HOME"};
    for(int i=0;i<3;i++)unsetenv(names[i]);
    mesa_driver_cache(NULL);mesa_driver_cache("");mesa_driver_cache("relative");
    assert(!getenv(names[0]));
    for(int i=0;i<3;i++){
        setenv(names[i],"chosen",1);
        mesa_driver_cache(path);
        assert(!strcmp(getenv(names[i]),"chosen"));
        if(i)assert(!getenv(names[0]));
        unsetenv(names[i]);
    }
    mesa_driver_cache(path);assert(!strcmp(getenv(names[0]),path));
}
""")

    def test_contiguous_vertex_bindings(self):
        src = (SRC / "gfx_vk_exec.c").read_text()
        i = src.index("    // vertex buffers: only group")
        self.run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint64_t VkBuffer,VkDeviceSize;
static struct {unsigned nbind;struct {unsigned binding;} bind[17];} k;
static struct {struct {uint64_t address,size;} vbuf[16];} S;
static struct {VkBuffer vb[17];VkDeviceSize vo[17];} g_bc,actual;
static int g_vb_coalesce, g_var_now, calls, fresh;
static unsigned mask;
#define VKRED_ONCE(...) ((void)0)
static int dbg_draw(void){return 0;}
static int bc_fresh(void){return fresh;}
static VkBuffer vk_default_attribute_buffer(void){return 99;}
static VkBuffer vk_zero_buffer(void){return 98;}
static VkBuffer primitive_buffer(uint64_t a,uint64_t n,VkDeviceSize *o,int kind){
    assert(n==64 && kind==2);*o=a*2;return a;
}
static void vkCmdBindVertexBuffers(int cb,unsigned first,unsigned n,VkBuffer *b,VkDeviceSize *o){
    assert(cb==1 && n && first+n<=17);
    calls++;
    for(unsigned j=0;j<n;j++){
        unsigned bit=1u<<(first+j);assert(!(mask&bit));mask|=bit;
        actual.vb[first+j]=b[j];actual.vo[first+j]=o[j];
    }
}
static void draw(int cb){
""" + src[i:src.index("    if (k.guest_filter > SP_BILINEAR)", i)] + r"""
}
int main(void){
    k.nbind=17;for(int i=0;i<17;i++)k.bind[i].binding=i;
    for(int i=0;i<16;i++){S.vbuf[i].size=64;S.vbuf[i].address=i+1;}
    for(int mode=0;mode<2;mode++){
        g_vb_coalesce=mode;fresh=1;calls=mask=0;draw(1);
        assert(mask==131071 && calls==(mode?1:17) && actual.vb[16]==99);
        fresh=0;
        for(unsigned diff=0;diff<65536;diff++){
            for(int i=0;i<16;i++)if(diff>>i&1)S.vbuf[i].address+=17;
            calls=mask=0;draw(1);
            assert(mask==diff && calls==__builtin_popcount(mode?diff&~(diff<<1):diff));
            for(int i=0;i<16;i++)assert(actual.vb[i]==S.vbuf[i].address && actual.vo[i]==2*actual.vb[i]);
        }
    }
}
""")

    def test_compute_recovery_scope(self):
        helper = (SRC / "gfx_vk_compute_recovery.inc").read_text()
        self.run_c(r"""
#define _GNU_SOURCE
#include <stdio.h>
#include <unistd.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define VK_UUID_SIZE 16
typedef struct { uint64_t key; uint32_t *spv,nspv; } vkshader_t;
static struct { unsigned driver_id;struct { unsigned vendorID, deviceID, driverVersion;
    unsigned char pipelineCacheUUID[VK_UUID_SIZE]; } props; } V;
""" + helper + r"""
int main(void){
    uint32_t code[]={17,3};
    vkshader_t shader={42,code,2};
    V.props.driverVersion=17;
    char dir[1024];assert(getcwd(dir,sizeof dir));
    setenv("DM_VK_PCACHE_DIR",dir,1);
    setenv("DM_VK_COMPUTE_CRASH_SKIP","0",1);
    compute_fault_init();assert(compute_fault_fd<0);
    unsetenv("DM_VK_COMPUTE_CRASH_SKIP");compute_fault_init();
    assert(compute_fault_fd>=0);
    compute_fault record={0};compute_fault_note(&record);
    assert(lseek(compute_fault_fd,0,SEEK_END)==0);
    assert(!compute_fault_match(&record,&shader,1,2,3));
    compute_fault_note(&record);
    close(compute_fault_fd);compute_fault_fd=-1;
    compute_fault_init();
    assert(compute_fault_count==1 && compute_fault_match(&record,&shader,1,2,3));
    assert(!compute_fault_match(&record,&shader,1,2,4));
    code[1]++;assert(!compute_fault_match(&record,&shader,1,2,3));code[1]--;
    V.props.pipelineCacheUUID[2]++;assert(!compute_fault_match(&record,&shader,1,2,3));
    V.props.pipelineCacheUUID[2]--;V.props.driverVersion++;
    assert(!compute_fault_match(&record,&shader,1,2,3));close(compute_fault_fd);
}
""")

    def test_radv_budget_and_miss(self):
        src=(SRC / "gfx_vk_exec.c").read_text()
        a=src.index("typedef struct { uint64_t frame, ns; unsigned attempts; } cache_probes;")
        b=src.index("static VkPipeline graphics_pipeline(",a)
        self.run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <pthread.h>
typedef void *VkPipeline, *VkPipelineLayout;
typedef int pkey,vkshader_t;
static struct {vkshader_t *sh[3];} S;
static pthread_mutex_t g_pipe_mu=PTHREAD_MUTEX_INITIALIZER;
static int can_reserve=1,claimed,hits,attempts;
static uint64_t g_tex_frame,now;
static VkPipeline response;
#define VK_NULL_HANDLE NULL
#define VK_PIPE_BUILDING 2
#define vk_pipe_reserve_locked(m,k,v) (claimed=can_reserve)
#define vk_pipe_finish_locked(m,k,c,v,p,s) (assert(claimed && (s)),claimed=0,1)
#define pipe_record(k) (++hits)
#define graphics_remember(k,p) assert(p==response)
#define vkDestroyPipeline(...) assert(0)
static uint64_t tick(void){return now;}
static VkPipeline build_pipeline_mode(const pkey *k,VkPipelineLayout layout,vkshader_t *const stg[3],int probe){
    assert(k && layout && stg && probe);attempts++;now+=500000;return response;
}
""" + src[a:b] + r"""
int main(void){
    cache_probes budget={0};
    for(int i=0;i<4;i++)assert(cache_probe_allow(&budget,0));
    assert(!cache_probe_allow(&budget,0) && cache_probe_allow(&budget,1));
    pkey k=1;
    assert(!try_cached_graphics(&k,&k) && !claimed && !hits);
    response=&k;
    assert(try_cached_graphics(&k,&k)==response && hits==1 && !claimed);
    assert(!try_cached_graphics(&k,&k) && attempts==2);
    g_tex_frame++;can_reserve=0;
    assert(!try_cached_graphics(&k,&k) && attempts==2);
    can_reserve=1;response=(VkPipeline)1;
    assert(!try_cached_graphics(&k,&k) && attempts==3 && !claimed && hits==1);
}
""")
