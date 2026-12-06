"""Staged guest replay is optional and never records before all preflight succeeds."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class GuestStagedIntegration(unittest.TestCase):
    def test_submission_order(self):
        s=(A/"gfx_vk_exec.c").read_text()
        record=s.split("static VkDescriptorSet guest_staged_record(",1)[1].split("\n}",1)[0]
        self.assertLess(record.index("dm_recon_pressure_critical"),record.index("vk_alloc_set("))
        self.assertLess(record.index("vk_alloc_set("),record.index("vk_replay_easu_pass_record("))
        self.assertLess(record.index("vk_replay_easu_pass_record("),record.index("guest_easu.pending=1"))
        self.assertIn("S.bound_pipe=VK_NULL_HANDLE;",record)
        self.assertIn("g_bc_stale=1;",record)
        self.assertIn("budget>32*DM_RECON_MIB",record)
        self.assertNotIn("vkWait",record)
        submit=s.split("static void guest_staged_submitted(",1)[1].split("\n}",1)[0]
        self.assertIn("vk_replay_easu_pass_finish(guest_easu.pass,guest_easu.slot,accepted,fence)",submit)
        self.assertNotIn("drawn",submit)
        self.assertIn("guest_staged_submitted(accepted,fence);",s)
        self.assertIn("if (source_ticket) guest_staged_source_trim();",s)
    def test_opt_in_and_fallback(self):
        s=(A/"gfx_vk_exec.c").read_text()
        self.assertIn('getenv("DM_VK_GUEST_STAGED_FSR")',s)
        self.assertIn('enabled = value && !strcmp(value,"auto") ? 2 : value && !strcmp(value,"1");',s)
        admission=s.split("static int guest_staged_admit(",1)[1].split("\n}",1)[0]
        for guard in ("dm_fsr_sharpness()<=0","guest_easu.pending","guest_easu.ticket==g_tex_frame+1",
                      "!g_guest_scene.image","S.pass_open!=2","P_ri.layerCount!=1","sc.extent.width!=ow.width"):
            self.assertIn(guard,admission)
        draw=s.split("if (!p && k.guest_filter==SP_FSR1 && defer_pass && guest_staged_admit() && guest_staged_choose(cb,&k))",1)[1]
        self.assertLess(draw.index("graphics_pipeline(&k,guest_layout)"),draw.index("guest_staged_record(cb)"))
        self.assertLess(draw.index("k.guest_filter=SP_FSR1;"),draw.index("if (!p) {"))
        self.assertLess(draw.index("guest_staged_record(cb)"),draw.index("pass_commit()"))
        header=(A/"spatial_upscaler.h").read_text()
        self.assertIn("mode==SP_GUEST_STAGED_FSR?SP_FSR1:mode",header)

    def test_compiled_admission_matrix(self):
        s=(A/"gfx_vk_exec.c").read_text()
        i=s.index("static int guest_staged_admit(void) {")
        body=s[i:s.index("\n}",i)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef struct { uint32_t width,height; } VkExtent2D;
typedef struct { int32_t x,y; } VkOffset2D;
typedef struct { VkOffset2D offset; VkExtent2D extent; } VkRect2D;
enum { VK_ATTACHMENT_STORE_OP_STORE=0 };
static int enabled,sharpness;
static int guest_staged_enabled(void){return enabled;}
static int dm_fsr_sharpness(void){return sharpness;}
static struct {uint64_t ticket;int pending;} guest_easu;
static uint64_t g_tex_frame;
static struct {uintptr_t image;} g_guest_scene;
static uintptr_t g_guest_sample_view;
static struct {int pass_open;float vp[1][4];} S;
static struct {uint32_t layerCount;VkRect2D renderArea;} P_ri;
static struct {int storeOp;} P_ca[1];
static struct {uint32_t w,h;} P_att[1];
static int g_pd_state,g_rs_audit,g_x_tracepass;
static struct {int usage;} g_sc;
static struct {int has_dynrender;} V;
static VkRect2D rect;
static VkRect2D scissor_rect(void){return rect;}
static uint64_t ticket,epoch;
static uint64_t vk_replay_current_source(void){return ticket;}
static uint64_t dm_front_lifecycle_epoch(void){return epoch;}
''' + body + r'''
int main(void){
    P_att[0].w=1920;P_att[0].h=1080;g_tex_frame=7;
    for(unsigned mask=0;mask<(1u<<18);mask++){
        enabled=!(mask&1);sharpness=(mask&2)?0:50;guest_easu.pending=!!(mask&4);guest_easu.ticket=(mask&8)?8:7;
        g_guest_scene.image=!(mask&16);g_guest_sample_view=!(mask&32);S.pass_open=(mask&64)?1:2;
        P_ri.layerCount=(mask&128)?2:1;P_ca[0].storeOp=!!(mask&256);g_pd_state=!!(mask&512);g_sc.usage=!!(mask&1024);
        g_rs_audit=!!(mask&2048);g_x_tracepass=(mask&4096)?0:-1;V.has_dynrender=!(mask&8192);
        rect=(VkRect2D){{0,0},{(mask&16384)?1919:1920,1080}};
        P_ri.renderArea=(VkRect2D){{0,0},{1920,(mask&32768)?1079:1080}};
        S.vp[0][0]=0;S.vp[0][1]=0;S.vp[0][2]=(mask&65536)?1919:1920;S.vp[0][3]=1080;
        ticket=(mask&131072)?0:1;epoch=0;
        assert(guest_staged_admit()==!mask);
    }
    ticket=1;enabled=1;sharpness=50;guest_easu.pending=0;guest_easu.ticket=7;g_guest_scene.image=g_guest_sample_view=1;S.pass_open=2;P_ri.layerCount=1;P_ca[0].storeOp=0;g_pd_state=g_sc.usage=g_rs_audit=0;g_x_tracepass=-1;V.has_dynrender=1;rect=(VkRect2D){{0,0},{1920,1080}};P_ri.renderArea=rect;S.vp[0][2]=S.vp[0][3]=0;assert(guest_staged_admit());epoch=1;assert(!guest_staged_admit());puts("262144 admission combinations, default viewport and paused lifecycle PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
