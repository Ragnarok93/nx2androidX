"""Reuse timeline execution proof without publishing guest or slot retirement."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class GPUCompletionBacklog(unittest.TestCase):
    def test_backlog_and_monotonic_proof(self):
        s=(A/'gfx_vk_core.c').read_text()
        def extract(name):
            a=s.index(name)
            return s[a:s.index('\n}',a)+2]
        helpers='\n'.join(extract(x) for x in (
            'static void gpu_execution_publish(', 'static VkResult gpu_execution_probe(', 'static int wait_fence(uint64_t f) {'))
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <pthread.h>
typedef int VkResult;
typedef struct {int sType;const void *pNext;unsigned flags,count;const int *semaphores;const uint64_t *values;} VkSemaphoreWaitInfo;
enum {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO=1,VK_SUCCESS=0,VK_TIMEOUT=2,VK_ERROR_DEVICE_LOST=-4,VK_ERROR_OUT_OF_HOST_MEMORY=-1,VK_REQUIRED_FENCE_WAIT_NS=2000000000};
static struct {int has_timeline,dev;} V={1,1};
static int g_timeline=2;
static uint64_t g_gpu_done,actual,guest_done,slot_ready,full_done;
static unsigned waits,probes,failures;static uint64_t probe_after;static int probe_fail,wait_fail;
static uint64_t vk_gpu_execution_done(void){return __atomic_load_n(&g_gpu_done,__ATOMIC_ACQUIRE);}
static int mtl_wait(uint64_t f,uint64_t ns){assert(ns==UINT64_MAX);return full_done>=f;}
static void replay_fail(const char *s,VkResult r){(void)s;assert(r!=VK_SUCCESS);failures++;}
static VkResult vkWaitSemaphores(int dev,const VkSemaphoreWaitInfo *wi,uint64_t ns){assert(dev==1&&wi->count==1&&*wi->semaphores==g_timeline&&ns==VK_REQUIRED_FENCE_WAIT_NS);waits++;if(wait_fail)return VK_TIMEOUT;if(actual<*wi->values)actual=*wi->values;return VK_SUCCESS;}
static VkResult vkGetSemaphoreCounterValue(int dev,int sem,uint64_t *v){assert(dev==1&&sem==g_timeline);probes++;if(probe_fail)return probe_fail;*v=actual;return VK_SUCCESS;}
'''+helpers+r'''
static int complete(uint64_t f,uint64_t tail){
 if(gpu_execution_probe(f,tail,&probe_after)==VK_ERROR_DEVICE_LOST){replay_fail("GPU timeline counter query",VK_ERROR_DEVICE_LOST);return 0;}
 if(!wait_fence(f))return 0;
 guest_done=f;return 1;
}
int main(void){
 unsigned cases=0;
 for(unsigned n=1;n<=64;n++)for(unsigned already=0;already<=n;already++)for(int fail=0;fail<2;fail++){
  g_gpu_done=guest_done=slot_ready=full_done=probe_after=0;actual=already;waits=probes=failures=0;probe_fail=fail?VK_ERROR_OUT_OF_HOST_MEMORY:VK_SUCCESS;wait_fail=0;
  for(uint64_t f=1;f<=n;f++){
   assert(complete(f,n));assert(vk_gpu_execution_done()>=f&&vk_gpu_execution_done()<=n&&guest_done==f&&!slot_ready&&!full_done);
  }
  assert(!failures);
  if(n>=3&&already>=3&&!fail)assert(waits<=n-already);
  if(n<3)assert(!probes&&waits==n);
  if(fail)assert(waits==n);
  assert(probes<=1);
  cases++;
 }
 g_gpu_done=guest_done=slot_ready=full_done=probe_after=0;actual=10;waits=probes=failures=0;probe_fail=wait_fail=0;
 assert(wait_fence(10));assert(vk_gpu_execution_done()==10&&!guest_done&&!slot_ready&&!full_done);
 assert(complete(2,10));assert(vk_gpu_execution_done()==10&&guest_done==2&&waits==1&&!probes);
 wait_fail=1;assert(!wait_fence(11));assert(vk_gpu_execution_done()==10&&failures==1);
 gpu_execution_publish(9);assert(vk_gpu_execution_done()==10);
 g_gpu_done=guest_done=slot_ready=full_done=probe_after=0;actual=10;waits=probes=failures=0;
 probe_fail=VK_ERROR_DEVICE_LOST;wait_fail=0;
 assert(!complete(1,10));assert(probes==1&&!waits&&failures==1&&!g_gpu_done&&!guest_done&&!slot_ready&&!full_done);
 printf("%u completion backlog combinations PASS; independent watermark and timeout checks PASS\n",cases);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
