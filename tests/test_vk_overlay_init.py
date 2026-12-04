"""Optional overlay infrastructure failures must leave no published partial state."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class OverlayInit(unittest.TestCase):
    def test_production_descriptor_and_shader_allocation(self):
        s=(A/'gfx_vk_present.c').read_text()
        start=s.index('static int overlay_init(void)')
        body=s[start:s.index('static int overlay_ready(',start)]
        code=r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <stdint.h>
#include <assert.h>
#define VKRED_ONCE(...) ((void)0)
static struct {VkDevice dev;} V;
typedef struct {float v[9];} ov_quad;
static struct {VkDescriptorSetLayout dsl;VkPipelineLayout layout;VkDescriptorPool pool;VkDescriptorSet set;VkSampler samp;} g_ov;
static const uint32_t overlay_vert_spv[]={0x07230203},overlay_frag_spv[]={0x07230203};
static unsigned step,fail,live;
#define H(T,n) ((T)(uintptr_t)(n))
static int next(void){return ++step!=fail;}
static VkResult vkCreateDescriptorSetLayout(VkDevice d,const VkDescriptorSetLayoutCreateInfo *i,const VkAllocationCallbacks *a,VkDescriptorSetLayout *v){
    (void)d;(void)a;assert(i->bindingCount==1);
    if(!next())return VK_ERROR_OUT_OF_HOST_MEMORY;
    live|=1;*v=H(VkDescriptorSetLayout,1);return VK_SUCCESS;
}
static VkResult vkCreatePipelineLayout(VkDevice d,const VkPipelineLayoutCreateInfo *i,const VkAllocationCallbacks *a,VkPipelineLayout *v){
    (void)d;(void)a;assert(live==1&&i->setLayoutCount==1&&*i->pSetLayouts);
    if(!next())return VK_ERROR_OUT_OF_HOST_MEMORY;
    live|=2;*v=H(VkPipelineLayout,2);return VK_SUCCESS;
}
static VkResult vkCreateDescriptorPool(VkDevice d,const VkDescriptorPoolCreateInfo *i,const VkAllocationCallbacks *a,VkDescriptorPool *v){
    (void)d;(void)a;assert(live==3&&i->maxSets==3);
    if(!next())return VK_ERROR_OUT_OF_HOST_MEMORY;
    live|=4;*v=H(VkDescriptorPool,4);return VK_SUCCESS;
}
static VkResult vkAllocateDescriptorSets(VkDevice d,const VkDescriptorSetAllocateInfo *i,VkDescriptorSet *v){
    (void)d;assert(live==7&&i->descriptorPool&&*i->pSetLayouts);
    if(!next())return VK_ERROR_OUT_OF_POOL_MEMORY;
    live|=8;*v=H(VkDescriptorSet,8);return VK_SUCCESS;
}
static VkResult vkCreateSampler(VkDevice d,const VkSamplerCreateInfo *i,const VkAllocationCallbacks *a,VkSampler *v){
    (void)d;(void)i;(void)a;assert(live==15);
    if(!next())return VK_ERROR_OUT_OF_HOST_MEMORY;
    live|=16;*v=H(VkSampler,16);return VK_SUCCESS;
}
static void vkDestroyDescriptorPool(VkDevice d,VkDescriptorPool v,const VkAllocationCallbacks *a){(void)d;(void)a;assert(v&&(live&4));live&=~12u;}
static void vkDestroyPipelineLayout(VkDevice d,VkPipelineLayout v,const VkAllocationCallbacks *a){(void)d;(void)a;assert(v&&(live&2)&&!(live&4));live&=~2u;}
static void vkDestroyDescriptorSetLayout(VkDevice d,VkDescriptorSetLayout v,const VkAllocationCallbacks *a){(void)d;(void)a;assert(v&&live==1);live=0;}
static VkResult vkCreateShaderModule(VkDevice d,const VkShaderModuleCreateInfo *i,const VkAllocationCallbacks *a,VkShaderModule *v){
    (void)d;(void)a;assert(i->codeSize==4);
    if(!next())return VK_ERROR_OUT_OF_HOST_MEMORY;
    unsigned bit=live&32?64:32;live|=bit;*v=H(VkShaderModule,bit);return VK_SUCCESS;
}
static void vkDestroyShaderModule(VkDevice d,VkShaderModule v,const VkAllocationCallbacks *a){(void)d;(void)a;unsigned bit=(unsigned)(uintptr_t)v;assert(live&bit);live&=~bit;}
'''+body+r'''
int main(void){
    for(fail=1;fail<=5;fail++){
        step=0;assert(!overlay_init()&&step==fail&&!live);
        assert(!g_ov.dsl&&!g_ov.layout&&!g_ov.pool&&!g_ov.set&&!g_ov.samp);
    }
    fail=step=0;assert(overlay_init()&&live==31&&step==5);
    assert(overlay_init()&&step==5);
    for(fail=1;fail<=2;fail++){
        VkShaderModule vm=VK_NULL_HANDLE,fm=VK_NULL_HANDLE;
        step=0;assert(!overlay_shader_modules(&vm,&fm)&&live==31&&!vm&&!fm);
    }
    VkShaderModule vm=VK_NULL_HANDLE,fm=VK_NULL_HANDLE;
    fail=step=0;assert(overlay_shader_modules(&vm,&fm)&&live==127&&vm&&fm);
    vkDestroyShaderModule(V.dev,vm,NULL);vkDestroyShaderModule(V.dev,fm,NULL);
    assert(live==31);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers','-I',str(A.parent/'third_party/vulkan-headers/include'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_overlay_creation_is_nonfatal(self):
        s=(A/'gfx_vk_present.c').read_text()
        body=s[s.index('static int overlay_ready('):s.index('// ---- frame pacing')]
        self.assertNotIn('VKCHK(',body)
        self.assertIn('if (!g_ov.pipe || g_ov.pfmt != g_sfmt)',body)
        self.assertIn('if (!overlay_init()) return 0;',body)
        self.assertIn('if (!overlay_shader_modules(&vm,&fm)) return 0;',body)
