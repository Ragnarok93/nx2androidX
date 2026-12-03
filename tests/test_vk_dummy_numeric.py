"""Numeric class of sampled fallback must match the rewritten shader."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class DummyNumeric(unittest.TestCase):
    def test_production_numeric_format(self):
        s=(A/'gfx_vk_tex.c').read_text()
        start=s.index('static int dummy_numeric_class(')
        end=s.index('VkImageView vk_dummy_view(',start)
        code='#include <assert.h>\n'+s[start:end]+r'''
int main(void){
    assert(dummy_numeric_class(0)==0&&dummy_guest_format(0)==0x25);
    assert(dummy_numeric_class(1)==1&&dummy_guest_format(1)==0x27);
    assert(dummy_numeric_class(2)==2&&dummy_guest_format(2)==0x28);
    assert(dummy_numeric_class(-1)==0&&dummy_numeric_class(3)==0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
        self.assertIn('cache[4][2][2][2][3]',s)
        self.assertIn('imgs[4][2][2][3]',s)
        self.assertIn('t.d.format = dummy_guest_format(numeric)',s)
        e=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('return s ? s : nearest ? vk_dummy_sampler_nearest() : vk_dummy_sampler();',e)
        self.assertIn('num = t ? view_num(t,v) : 0;',e)
        self.assertIn('storage, num);',e)

    def test_exact_integer_storage_fallback(self):
        s=(A/'gfx_vk_tex.c').read_text()
        start=s.index('static int dummy_storage_guest_format(')
        end=s.index('VkImageView vk_dummy_storage_view(',start)
        code='#include <assert.h>\n'+s[start:end]+r'''
int main(void){
    assert(dummy_storage_guest_format(23)==0x28);
    assert(dummy_storage_guest_format(24)==0x0c);
    assert(dummy_storage_guest_format(32)==0x27);
    assert(dummy_storage_guest_format(33)==0x0b);
    assert(dummy_storage_guest_format(34)==0x3e);
    assert(!dummy_storage_guest_format(40));
    assert(!dummy_storage_guest_format(0));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
        e=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('if (!ii[nii].imageView) {g_rs_collect=NULL;return VK_NULL_HANDLE;}',e)
        self.assertIn('if (!sets[S.sh[st]->set])',e)
        self.assertIn('if (!set) { g_compute_failed++; return; }',e)

    def test_ordinary_dummy_allocation_failure(self):
        root=A.parents[2]
        s=(A/'gfx_vk_tex.c').read_text()
        body=s[s.index('static int dummy_numeric_class('):s.index('// Exact integer storage fallbacks')]
        code=r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <assert.h>
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
#define VKLOG(...) ((void)0)
typedef struct {VkFormat vk;} vkfmt_t;
typedef struct {VkImage img;VkFormat fmt;uint32_t layers;} vkimg_t;
static struct {VkDevice dev;} V;
static int fail_image,fail_view,allocs,prepares,clears,creates;
static vkimg_t im={.img=(VkImage)(uintptr_t)1,.fmt=VK_FORMAT_R8G8B8A8_UNORM,.layers=6};
static const vkfmt_t *vk_fmt(int n){static vkfmt_t f={VK_FORMAT_R8G8B8A8_UNORM};(void)n;return &f;}
static vkimg_t *img_new(const tex_t *t,const vkfmt_t *f){assert(t&&f);++allocs;return fail_image?NULL:&im;}
static VkCommandBuffer vk_upload_cmd(void){return (VkCommandBuffer)(uintptr_t)1;}
static void vk_tex_prepare(VkCommandBuffer cb,vkimg_t *p){assert(cb&&p);++prepares;}
static void vkCmdClearColorImage(VkCommandBuffer cb,VkImage i,VkImageLayout l,const VkClearColorValue *z,uint32_t n,const VkImageSubresourceRange *r){assert(cb&&i&&l==VK_IMAGE_LAYOUT_GENERAL&&z&&n==1&&r);++clears;}
static VkResult vkCreateImageView(VkDevice d,const VkImageViewCreateInfo *c,const VkAllocationCallbacks *a,VkImageView *v){(void)d;assert(c&&c->image&&!a);++creates;if(fail_view)return VK_ERROR_OUT_OF_DEVICE_MEMORY;*v=(VkImageView)(uintptr_t)2;return VK_SUCCESS;}
'''+body+r'''
int main(void){
    fail_image=1;
    assert(!vk_dummy_view(1,0,0,0,0)&&allocs==1&&!prepares&&!clears&&!creates);
    fail_image=0;fail_view=1;
    assert(!vk_dummy_view(1,0,0,0,0)&&allocs==2&&prepares==1&&clears==1&&creates==1);
    fail_view=0;
    assert(vk_dummy_view(1,0,0,0,0)&&allocs==2&&creates==2);
    assert(vk_dummy_view(1,0,0,0,0)&&allocs==2&&creates==2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-misleading-indentation','-pthread','-I',str(root),'-I',str(root/'nxnative/dm/gfx/nvn/include'),'-I',str(root/'nxnative/dm/third_party/vulkan-headers/include'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
