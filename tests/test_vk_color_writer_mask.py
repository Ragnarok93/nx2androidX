"""Color alias publication follows recorded draw outputs rather than prepared draws."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ColorWriterMask(unittest.TestCase):
    def test_alias_publication_tracks_recorded_outputs(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        m = src.index('static unsigned bc_copyback_mask(')
        mask = src[m:src.index('\n}',m)+2]
        start = src.index('        written = g_pass_draws ? 0xffu : P_color_cleared;')
        end = src.index('\n', src.index('vk_tex_bc_alias_publish(vk_cmd(), P_att[a].im);', start))
        fixture = r'''#include <stdint.h>
#include <assert.h>
static unsigned written,g_pass_draws,P_color_cleared,P_color_drawn,published,backed,noted;
static struct {int rp_pass;} S;
static int g_input_pending,g_pass_wmem;
enum {VK_ATTACHMENT_LOAD_OP_LOAD=0,VK_ATTACHMENT_STORE_OP_STORE=0};
static struct {int loadOp,storeOp;} P_ca[8];
static struct {unsigned im;} P_att[9];
static unsigned P_ds_drawn;
static struct {unsigned target;} g_rs_frame;
static int g_rs_replay,rs_scene_active;
static unsigned rs_scene_publish_ds(unsigned im,unsigned mask){assert(im);return mask;}
static void rs_scene_end(int cb,unsigned mask,unsigned ds){assert(cb && mask==(P_color_cleared|P_color_drawn) && !ds);}
static int vk_cmd(void){return 1;}
static void vkCmdEndRenderPass(int cb){(void)cb;}
static void vkCmdEndRendering(int cb){(void)cb;}
static void guest_staged_timing_end(int cb){(void)cb;} /* timing is exercised by its own fixture */
static void input_capture_end_pass(void){}
static void bc_draw_back(unsigned mask){backed=mask;}
static void vk_tex_bc_alias_publish(int cb,unsigned slot){(void)cb;published|=1u<<slot;}
enum { VK_CONTENT_GPU = 1 };
static void vk_tex_note_content_write(unsigned slot,unsigned kind){assert(kind==VK_CONTENT_GPU);noted|=1u<<slot;}
''' + mask + r'''
static void publish(void){
'''
        cases = r'''
}
int main(void){
    for(unsigned i=0;i<8;i++)P_att[i].im=i;
    g_pass_draws=1;P_color_drawn=0x12;P_color_cleared=0x80;
    publish();assert(published==0x92 && backed==0x92 && noted==0x92);
    published=noted=0;P_color_drawn=0;P_color_cleared=0;
    publish();assert(!published && !backed && !noted);
    published=noted=0;g_pass_draws=0;P_color_cleared=4;
    publish();assert(published==4 && backed==4 && noted==4);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_final_pipeline_mask_and_recording(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('static unsigned color_draw_candidates(')
        end = src.index('\n}', src.index('static void note_color_draw(',start))+2
        fixture = r'''#include <stdint.h>
#include <assert.h>
static unsigned P_color_drawn,g_draw_color_candidates,P_ds_drawn,g_draw_ds_candidates;
'''
        cases = r'''
int main(void){
    uint32_t masks[8]={0,15,0,0,8,0,0,16};
    assert(color_draw_candidates(masks,8,0)==0x12);
    assert(color_draw_candidates(masks,4,0)==2);
    assert(!color_draw_candidates(masks,8,1));
    assert(color_draw_candidates(masks,99,0)==0x12);
    g_draw_ds_candidates=4;g_draw_color_candidates=0x12;note_color_draw(0);assert(!P_color_drawn && !P_ds_drawn);
    note_color_draw(1);assert(P_color_drawn==0x12 && P_ds_drawn==4);
    g_draw_color_candidates=0x40;note_color_draw(3);assert(P_color_drawn==0x52);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
