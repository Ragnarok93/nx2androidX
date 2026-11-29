"""Exercise exact native backing adoption and retirement, without a Vulkan device."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class NativeBackingLease(unittest.TestCase):
    def test_native_adoption_and_replay_retirement_keep_consumers_alive(self):
        source = (ROOT/'gfx_vk_tex.c').read_text()
        start = source.index('void vk_rs_variant_destroy(')
        end = source.index('void vk_rs_variant_clear(', start)
        block = source[start:end]
        start = source.index('vk_rs_variant *vk_present_backing_acquire(')
        end = source.index('void vk_rs_variant_destroy(', start)
        acquire = source[start:end]
        start = source.index('if (im->rs_backing) vk_rs_variant_retire(im->rs_backing);', source.index('static void img_drop('))
        end = source.index('free(im); }', start)
        retirement = source[start:end]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdatomic.h>
#define VK_IMAGE_LAYOUT_GENERAL 1
#define VK_NULL_HANDLE 0
typedef struct vk_rs_variant {
    unsigned image,view,memory; void *suballocation;
    uint64_t bytes,native_bytes,generation;
    unsigned restore_budget,native_only,layout,format,aspect;
    uint32_t logical_w,logical_h,physical_w,physical_h;
    _Atomic unsigned refs;
} vk_rs_variant;
typedef struct {
    unsigned img,mem,layout,fmt,aspect,w,h,rs_presented;
    void *sub; vk_rs_variant *rs_backing,*present_backing;
} vkimg_t;
static struct { int dev; } V;
static unsigned image_destroyed, memory_freed, slot_freed, view_destroyed, budget_released, direct;
static uint64_t g_rs_generation;
static int g_rs_restore_budget,g_rs_budget;
static vk_rs_variant *retired;
static void vkDestroyImageView(int dev,unsigned view,void *p) { (void)dev;(void)view;(void)p;++view_destroyed; }
static void vkDestroyImage(int dev,unsigned im,void *p) { (void)dev;(void)im;(void)p;++image_destroyed; }
static void vkFreeMemory(int dev,unsigned mem,void *p) { (void)dev;(void)mem;(void)p;assert(image_destroyed>memory_freed+slot_freed);++memory_freed; }
void img_sub_free_(void *sub) { assert(sub && image_destroyed>memory_freed+slot_freed);++slot_freed; }
static void nx_rs_release(int *budget,uint64_t n) { (void)budget;(void)n;++budget_released; }
static void vk_rs_variant_retire(vk_rs_variant *v) { assert(!retired);retired=v; }
static void vk_defer_free_image_sub(unsigned im,void *sub) { (void)im;(void)sub;++direct; }
static void vk_defer_free_image(unsigned im,unsigned mem) { (void)im;(void)mem;++direct; }
'''+acquire+block+r'''
static void drop(vkimg_t *im) {
'''+retirement+r'''
}
static void replay_done(void) { vk_rs_variant *v=retired;retired=NULL;vk_rs_variant_destroy(v); }
static vkimg_t native(void *sub) {
    return (vkimg_t){.img=10,.mem=11,.layout=VK_IMAGE_LAYOUT_GENERAL,.fmt=1,.aspect=1,
        .w=1920,.h=1080,.rs_presented=1,.sub=sub};
}
int main(int argc,char **argv) {
    (void)argv;
    if (argc>1) {
        vk_rs_variant *v=calloc(1,sizeof *v);assert(v);
        atomic_init(&v->refs,1);v->image=10;v->memory=11;v->suballocation=(void*)1;
        vk_rs_variant_destroy(v);
        assert(image_destroyed==1 && slot_freed==1 && !memory_freed);
        return 0;
    }
    vkimg_t im=native((void*)1);
    vk_rs_variant *a=vk_present_backing_acquire(&im),*b=vk_present_backing_acquire(&im);
    assert(a && a==b && a==im.present_backing && !im.rs_backing);
    assert(a->physical_w==1920 && a->physical_h==1080 && a->image==10 && a->suballocation==im.sub);
    assert(atomic_load(&a->refs)==3);
    drop(&im);assert(retired==a && !direct);replay_done();
    assert(atomic_load(&a->refs)==2 && !image_destroyed);
    vk_rs_variant_destroy(a);assert(!image_destroyed);
    vk_rs_variant_destroy(b);assert(image_destroyed==1 && slot_freed==1 && !memory_freed && !budget_released);
    im=native(NULL);a=vk_present_backing_acquire(&im);assert(a);
    vk_rs_variant_destroy(a);assert(image_destroyed==1);drop(&im);replay_done();
    assert(image_destroyed==2 && memory_freed==1 && slot_freed==1);
    // Existing native resolution variants keep the original budget/owner.
    im=native(NULL);a=calloc(1,sizeof *a);assert(a);atomic_init(&a->refs,1);
    a->image=im.img;a->memory=im.mem;a->layout=im.layout;a->format=im.fmt;a->aspect=im.aspect;
    a->logical_w=a->physical_w=im.w;a->logical_h=a->physical_h=im.h;a->bytes=100;
    im.rs_backing=a;b=vk_present_backing_acquire(&im);assert(b==a && !im.present_backing);
    drop(&im);replay_done();assert(image_destroyed==2);vk_rs_variant_destroy(b);
    assert(image_destroyed==3 && memory_freed==2 && budget_released==1);
    im=native(NULL);im.rs_presented=0;assert(!vk_present_backing_acquire(&im));
    im=native(NULL);im.layout=0;assert(!vk_present_backing_acquire(&im));
    im=native(NULL);im.mem=0;assert(!vk_present_backing_acquire(&im));
    im=native(NULL);a=vk_present_backing_acquire(&im);assert(a);
    im.w=1280;assert(!vk_present_backing_acquire(&im)&&atomic_load(&a->refs)==2);
    im.w=1920;im.img=12;assert(!vk_present_backing_acquire(&im)&&atomic_load(&a->refs)==2);
    im.img=10;drop(&im);replay_done();vk_rs_variant_destroy(a);
    assert(image_destroyed==4 && memory_freed==3 && slot_freed==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(src),'-o',str(exe)],check=True)
            for args in ([str(exe)], [str(exe),'suballocation']):
                with self.subTest(args=args[1:]):
                    result=subprocess.run(args,capture_output=True,text=True,timeout=10)
                    self.assertEqual(result.returncode,0,result.stderr)
