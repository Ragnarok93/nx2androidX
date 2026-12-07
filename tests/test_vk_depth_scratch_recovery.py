"""Depth scaling scratch growth must retain the last valid allocation on failure."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class DepthScratchRecovery(unittest.TestCase):
    def test_transactional_growth(self):
        src=(A/'gfx_vk_exec.c').read_text()
        a=src.index('static int dsc_buf(')
        fn=src[a:src.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
typedef uint64_t VkDeviceSize;typedef unsigned VkBuffer,VkDeviceMemory;
#define VK_NULL_HANDLE 0
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO 2
#define VK_BUFFER_USAGE_STORAGE_BUFFER_BIT 1
#define VK_BUFFER_USAGE_TRANSFER_SRC_BIT 2
#define VK_BUFFER_USAGE_TRANSFER_DST_BIT 4
#define VK_SHARING_MODE_EXCLUSIVE 0
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 1
#define VK_SUCCESS 0
static struct {int dev;} V={1};
static struct {VkBuffer b[2];VkDeviceMemory m[2];VkDeviceSize n[2];unsigned set;} g_dsc;
typedef struct {unsigned sType;void *next;unsigned flags;VkDeviceSize size;unsigned usage,sharing;} VkBufferCreateInfo;
typedef struct {unsigned sType;void *next;VkDeviceSize size;uint32_t type;} VkMemoryAllocateInfo;
typedef struct {VkDeviceSize size;uint32_t memoryTypeBits;} VkMemoryRequirements;
static unsigned fail,created,allocated,destroyed,freed,deferred;
static void vk_defer_free_buffer(VkBuffer b,VkDeviceMemory m){assert(b==11&&m==12);deferred++;}
static int vkCreateBuffer(int d,const VkBufferCreateInfo *ci,void *a,VkBuffer *b){assert(d&&ci->size>=2097152&&!a);if(fail==1)return -2;created++;*b=21;return 0;}
static void vkGetBufferMemoryRequirements(int d,VkBuffer b,VkMemoryRequirements *r){assert(d&&b==21);*r=(VkMemoryRequirements){3145728,1};}
static uint32_t vk_mem_type(uint32_t bits,unsigned prop,unsigned avoid){assert(bits==1&&prop==1&&!avoid);return fail==2?UINT32_MAX:0;}
static int vkAllocateMemory(int d,const VkMemoryAllocateInfo *a,void *p,VkDeviceMemory *m){assert(d&&a->size==3145728&&!p&&a->type==0);if(fail==3)return -2;allocated++;*m=22;return 0;}
static int vkBindBufferMemory(int d,VkBuffer b,VkDeviceMemory m,uint64_t off){assert(d&&b==21&&m==22&&!off);return fail==4?-2:0;}
static void vkDestroyBuffer(int d,VkBuffer b,void *p){assert(d&&b==21&&!p);destroyed++;}
static void vkFreeMemory(int d,VkDeviceMemory m,void *p){assert(d&&m==22&&!p);freed++;}
'''+fn+r'''
int main(void){
 (void)vkFreeMemory;
 for(fail=1;fail<=4;fail++){
    g_dsc.b[0]=11;g_dsc.m[0]=12;g_dsc.n[0]=1048576;g_dsc.set=31;
    created=allocated=destroyed=freed=deferred=0;
    assert(!dsc_buf(0,2097152));
    assert(g_dsc.b[0]==11&&g_dsc.m[0]==12&&g_dsc.n[0]==1048576&&g_dsc.set==31&&!deferred);
    assert(created==destroyed&&allocated==freed);
 }
 fail=0;created=allocated=destroyed=freed=deferred=0;
 assert(dsc_buf(0,2097152));assert(g_dsc.b[0]==21&&g_dsc.m[0]==22&&g_dsc.n[0]==3145728&&!g_dsc.set&&deferred==1);
 assert(dsc_buf(0,2097152)&&created==1&&allocated==1&&deferred==1);
 assert(!dsc_buf(0,UINT64_MAX)&&created==1&&g_dsc.n[0]==3145728);
 assert(!dsc_buf(0,0)&&created==1);
 puts("depth scratch transactional growth PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
