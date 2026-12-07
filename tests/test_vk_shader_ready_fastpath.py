"""Skip descriptor readiness reflection only when no GPU or linear attachment writes can be pending."""
from pathlib import Path
import subprocess
import tempfile
import unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class ShaderReadyFastpath(unittest.TestCase):
    def test_pending_writer_and_linear_attachment_gate(self):
        core=(A/'gfx_vk_core.c').read_text()
        replay=(A/'gfx_vk_exec.c').read_text()
        start=core.find('int vk_cpu_has_pending_writes(')
        helper=core[start:core.index('\n}',start)+2] if start>=0 else ''
        start=replay.index('static void shader_cpu_ready(')
        ready=replay[start:replay.index('\n}',start)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#define VK_DESC_CPU_READY 32
#define RK_TEX_UBO 1
#define RK_TBUF_UBO 2
#define RK_IMG_UBO 3
#define RK_SBUF_UBO 4
#define RS_UBO 1
typedef struct {int kind,reg,off,count,samp,samp_arg;} dmsv_bind;
typedef struct {unsigned desc_traits;const dmsv_bind *b;int nbind;} vkshader_t;
typedef struct {uint64_t addr,size;} p_bind_buf;
static struct {p_bind_buf ubo[6][16];int pass_open;} S;
static int g_vk_cpu_ready=1,g_lin_back=1,g_pass_draws=1,P_cleared,P_color_cleared;
static unsigned reads;
static unsigned vk_descriptor_traits_get(unsigned *p,const dmsv_bind *b,int n){(void)p;(void)b;(void)n;return VK_DESC_CPU_READY;}
static void uniform_ready(int stage,int reg,int off,unsigned count){assert(stage==1&&reg>=0&&off>=0&&count);reads++;}
static void cpu_ready(uint64_t a,uint64_t n){assert(a&&n);reads++;}
static struct {uint64_t fence;} g_gw[4];static size_t g_ngw;static uint64_t done,g_infl_racy_fence;
static uint64_t guest_memory_done(void){return done;}
'''+helper+'\n'+ready+r'''
int main(void){
    dmsv_bind binds[3]={{.kind=RK_TEX_UBO,.reg=1,.count=32},{.kind=RK_SBUF_UBO,.reg=2},{.samp=RS_UBO,.samp_arg=3}};
    vkshader_t shader={0,binds,3};S.ubo[1][2]=(p_bind_buf){100,8};
    (void)P_cleared;(void)guest_memory_done;(void)g_gw;(void)g_ngw;(void)g_infl_racy_fence;
    for(int i=0;i<10000;i++){shader_cpu_ready(&shader,1);}assert(!reads);
    g_ngw=1;g_gw[0].fence=1;done=1;shader_cpu_ready(&shader,1);assert(!reads);
    g_gw[0].fence=2;shader_cpu_ready(&shader,1);assert(reads==3);
    done=2;g_infl_racy_fence=3;shader_cpu_ready(&shader,1);assert(reads==6);
    done=3;S.pass_open=1;shader_cpu_ready(&shader,1);assert(reads==9);
    g_lin_back=0;shader_cpu_ready(&shader,1);assert(reads==9);
    g_lin_back=1;g_pass_draws=0;shader_cpu_ready(&shader,1);assert(reads==9);
    P_color_cleared=1;shader_cpu_ready(&shader,1);assert(reads==12);
    g_vk_cpu_ready=0;shader_cpu_ready(&shader,1);assert(reads==12);
    puts("10000 no-writer shader preflights skipped; live and linear dependencies preserved");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
