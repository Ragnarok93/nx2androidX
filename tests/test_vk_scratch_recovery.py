"""Fault-inject recoverable scratch growth; do not publish partial allocations."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class ScratchRecovery(unittest.TestCase):
    def test_failed_growth_is_not_published(self):
        core=(A/'gfx_vk_core.c').read_text()
        a=core.index('static int scratch_span(')
        b=core.index('void *vk_scratch(',a)
        helper=core[a:b]
        a=core.find('void *vk_scratch_try(',b)
        if a<0: a=b
        alloc=core[a:core.index('\n}',a)+2]
        name='vk_scratch_try' if 'void *vk_scratch_try(' in alloc else 'vk_scratch'
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <stdatomic.h>
typedef uint64_t VkDeviceSize;typedef unsigned VkBuffer,VkDeviceMemory;typedef int VkResult;
#define VK_SUCCESS 0
#define VK_ERROR_OUT_OF_HOST_MEMORY -1
#define VK_ERROR_OUT_OF_DEVICE_MEMORY -2
#define VK_ERROR_MEMORY_MAP_FAILED -5
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO 2
#define POOL_USAGE 3
#define VK_SHARING_MODE_EXCLUSIVE 0
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 1
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 2
#define VK_WHOLE_SIZE UINT64_MAX
#define SCRATCH_BLOCK 64
#define die(...) abort()
#define VKCHK(x) do {VkResult r_=(x);if(r_<0)die();}while(0)
typedef struct {unsigned sType;void *next;unsigned flags;VkDeviceSize size;unsigned usage,sharing;} VkBufferCreateInfo;
typedef struct {unsigned sType;void *next;VkDeviceSize size;uint32_t type;} VkMemoryAllocateInfo;
typedef struct {VkDeviceSize size;uint32_t memoryTypeBits;} VkMemoryRequirements;
typedef struct {VkBuffer b;VkDeviceMemory m;uint8_t *p;VkDeviceSize size,used,allocation;} scratch_blk;
typedef struct {scratch_blk *blk;int nblk,capblk;} vksub_t;
static vksub_t slot;static vksub_t *cur(void){return &slot;}
static struct {int dev,has_bc,bc_cpu_mask;} V={1,0,0};
static _Atomic uint64_t g_bc_scratch_bytes;
static unsigned fail,live_b,live_m,attempts;static uint8_t backing[64];
static VkResult vkCreateBuffer(int dev,const VkBufferCreateInfo *bi,void *p,VkBuffer *b){assert(dev==1&&bi->size==64&&!p);attempts++;if(fail==1)return -2;*b=1;live_b++;return 0;}
static void vkGetBufferMemoryRequirements(int dev,VkBuffer b,VkMemoryRequirements *r){assert(dev&&b);*r=(VkMemoryRequirements){64,1};}
static uint32_t vk_mem_type(uint32_t bits,unsigned want,unsigned avoid){assert(bits==1&&want==3&&!avoid);return fail==2?UINT32_MAX:0;}
static VkResult vkAllocateMemory(int dev,const VkMemoryAllocateInfo *ai,void *p,VkDeviceMemory *m){assert(dev&&ai->size==64&&!p&&ai->type==0);if(fail==3)return -1;*m=2;live_m++;return 0;}
static VkResult vkBindBufferMemory(int d,VkBuffer b,VkDeviceMemory m,uint64_t off){assert(d&&b==1&&m==2&&!off);return fail==4?-2:0;}
static VkResult vkMapMemory(int d,VkDeviceMemory m,uint64_t off,uint64_t size,int flags,void **p){assert(d&&m==2&&!off&&size==VK_WHOLE_SIZE&&!flags);if(fail==5)return -5;*p=backing;return 0;}
static void vkDestroyBuffer(int dev,VkBuffer b,void *p){assert(dev&&b==1&&!p&&live_b);live_b--;}
static void vkFreeMemory(int dev,VkDeviceMemory m,void *p){assert(dev&&m==2&&!p&&live_m&&!live_b);live_m--;}
'''+helper+alloc+'\n#define TRY '+name+r'''
int main(void){
    VkBuffer b=99;VkDeviceSize o=99;
    for(fail=1;fail<=5;fail++){
        assert(!TRY(16,16,&b,&o));assert(!slot.nblk&&!live_b&&!live_m&&!g_bc_scratch_bytes&&b==99&&o==99);
    }
    fail=0;assert(TRY(16,16,&b,&o)==backing&&b==1&&o==0&&slot.nblk==1&&live_b==1&&live_m==1&&g_bc_scratch_bytes==64);
    assert(TRY(16,16,&b,&o)==backing+16&&o==16&&attempts==6);
    vkDestroyBuffer(V.dev,b,NULL);vkFreeMemory(V.dev,2,NULL);free(slot.blk);
    puts("five staging failure injections and successful reuse PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_packaged_upload_uses_bounded_retry(self):
        src=(A/'gfx_vk_tex.c').read_text()
        a=src.index('static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {')
        fn=src[a:src.index('\n}',a)+2]
        self.assertEqual(fn.count('vk_scratch_try('),4)
        self.assertNotIn('vk_scratch(',fn)
        self.assertIn('if (!dst) { im->pkg_upload_pending=1; goto finish; }',fn)
        self.assertEqual(fn.count('if (!dst) { im->pkg_upload_pending=1; goto finish; }'),2)
        self.assertEqual(fn.count('free(blocks);'),1)
        self.assertIn('finish:\n    free(blocks);',fn)
        self.assertEqual(fn.count('if (!stencil) { im->pkg_upload_pending=1; goto finish; }'),2)
        self.assertIn('if (defer_init && !recorded_upload) vk_tex_prepare(cb,im);',fn)
