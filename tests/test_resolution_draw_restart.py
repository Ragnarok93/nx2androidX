"""Exercise the real post-descriptor draw splits with a changing private raster."""
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class DrawRestart(unittest.TestCase):
    def test_fragment_support_after_split(self):
        src = (DM / 'android/gfx_vk_exec.c').read_text()
        helpers = src[src.index('static float rs_draw_scale('):src.index('static int prepare_draw(')]
        start = src.index('    g_input_collect_descriptors = g_guest_filter_check = 0;', src.index('    int guest_proven ='))
        end = src.index('    if (guest_admitted) k.guest_filter', start)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'restart'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', DM / 'third_party/vulkan-headers/include',
                            '-x', 'c', '-', '-o', exe], check=True, text=True,
                           input=MOCK + helpers + DRAW + src[start:end] + CASES)
            subprocess.run([exe], check=True, timeout=5)


MOCK = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stddef.h>
enum { RK_SUPPORT=1, RD_UBO=0 };
typedef struct {int kind,desc,binding,count;} dmsv_bind;
typedef struct {
    VkDescriptorSetLayout dsl; int set,nbind; const dmsv_bind *b; int dyn[96];
} vkshader_t;
static dmsv_bind bindings[]={{2,2,6,0},{RK_SUPPORT,RD_UBO,3,1},{3,RD_UBO,11,1}};
static vkshader_t fs={(VkDescriptorSetLayout)4,1,3,bindings,{0,0,1}};
static struct { vkshader_t *sh[3]; } S={{NULL,&fs,NULL}};
static struct { VkDevice dev; } V;
static struct { int skip_rt; } g_vkst;
static struct { vkshader_t *s; } g_smemo[3];
static struct { int raster_discard; } k;
static int g_order_check,g_pass_wmem,g_order_ended,g_order_kept;
static int g_input_collect_descriptors,g_guest_filter_check;
static int rs_scene_active,g_rs_pass_scaled,alias,feedback,updates,fail,restarts;
static struct { float scale; } g_rs_raster;
static float restart[2],written;
static uint64_t g_set_new;
static int vk_tex_bc_alias_pending(void) { return alias; }
static int vk_cmd(void) { return restarts+1; }
static int vk_tex_bc_alias_flush(int cb) { assert(alias&&cb==1);alias=0;return 1; }
static void vk_end_pass(void) { rs_scene_active=g_rs_pass_scaled=0; }
static int begin_draw_pass(void) {
    assert(restarts<2);
    g_rs_raster.scale=restart[restarts++];
    rs_scene_active=g_rs_pass_scaled=g_rs_raster.scale!=1.f;
    return 1;
}
static int shader_wmem(vkshader_t *s) { (void)s; return 0; }
static int order_feedback(int n) { assert(n==3);return feedback; }
static void vk_img_barrier_all(int cb) { assert(cb==vk_cmd()); }
static int vk_shader_resolution_support(const vkshader_t *s,float scale,void *samples,int count,
                                        VkDescriptorBufferInfo *out) {
    assert(s==&fs && !samples && !count);
    if(fail) return 0;
    written=scale;
    *out=(VkDescriptorBufferInfo){(VkBuffer)9,32,64};
    return 1;
}
static VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout) {
    assert(layout==fs.dsl);
    return (VkDescriptorSet)7;
}
static void vkUpdateDescriptorSets(VkDevice dev,uint32_t nw,const VkWriteDescriptorSet *w,
                                   uint32_t nc,const VkCopyDescriptorSet *c) {
    assert(dev==V.dev && nw==1 && nc==2);
    assert(w->dstSet==(VkDescriptorSet)7 && w->dstBinding==3 && w->descriptorCount==1);
    assert(w->descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && w->pBufferInfo->offset==32);
    for(uint32_t i=0;i<nc;i++) {
        assert(c[i].srcSet==(VkDescriptorSet)5 && c[i].dstSet==w->dstSet);
        assert(c[i].srcBinding==c[i].dstBinding && !c[i].srcArrayElement && !c[i].dstArrayElement);
        assert(c[i].dstBinding==(i?11u:6u) && c[i].descriptorCount==(i?1u:32u));
    }
    updates++;
}
'''

DRAW = r'''
static int draw(float old,float next,float last,int flush,int order) {
    VkDescriptorSet sets[5]={(VkDescriptorSet)1,(VkDescriptorSet)5};
    int guest_admitted=1,guest_temporal=1,cb=1;
    const char *guest_rejection=NULL;
    alias=flush; g_order_check=order; feedback=order==1;
    g_rs_raster.scale=old; rs_scene_active=g_rs_pass_scaled=old!=1.f;
    restart[0]=next; restart[1]=last; restarts=updates=0; g_set_new=0;
'''
CASES = r'''
    assert(cb==vk_cmd() && !alias && !g_order_check);
    assert(restarts==flush+(order==1));
    if(restarts) assert(!guest_admitted && !guest_temporal && guest_rejection);
    assert(sets[0]==(VkDescriptorSet)1);
    assert(sets[1]==(VkDescriptorSet)(uintptr_t)(updates?7:5));
    assert(g_set_new==(uint64_t)updates);
    return 1;
}
int main(void) {
    assert(draw(.75f,1,1,1,0) && updates==1 && written==1.f);
    assert(draw(1,1.25f,1,0,1) && updates==1 && written==1.25f);
    assert(draw(1,1.25f,.75f,1,1) && updates==1 && written==.75f);
    assert(draw(1,1.25f,1,1,1) && !updates);
    assert(draw(.75f,.75f,1,0,1) && !updates);
    assert(draw(.75f,1,1,0,2) && !updates && g_order_kept==1);
    assert(draw(1,1,1,1,1) && !updates);
    assert(draw(1,1,1,0,0) && !updates);
    k.raster_discard=1; assert(draw(.75f,1,1,0,1) && !updates); k.raster_discard=0;
    S.sh[1]=NULL; assert(draw(1,2,1,1,0) && !updates); S.sh[1]=&fs;
    fs.nbind=1; assert(draw(1,2,1,1,0) && !updates); fs.nbind=3;
    fail=1; assert(!draw(1,2,1,1,0) && !updates && g_vkst.skip_rt==1);
}
'''
