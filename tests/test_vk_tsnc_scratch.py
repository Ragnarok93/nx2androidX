"""Execute the slot recycle code with simulated fences and a monotonic clock."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1]/'nxnative/dm/android'


class Staging(unittest.TestCase):
    def test_idle_excess(self):
        core = (SRC/'gfx_vk_core.c').read_text()
        start = core.index('static int slot_recycle(')
        end = core.index('\n}', start)+2
        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "gfx_vk_bc_pressure.h"
typedef uint64_t VkDeviceSize;
#define SCRATCH_BLOCK (8u<<20)
#define VKLOG(...) ((void)(available))
typedef struct { int b,m; uint64_t used,allocation,idle_since; } scratch_blk;
typedef struct { uint64_t fence; scratch_blk blk[10]; int nblk; } vksub_t;
static uint64_t g_slot_ready,clock_ns=10;
static _Atomic uint64_t g_bc_low_ns,g_bc_available_kb,g_bc_scratch_bytes;
static struct { int has_bc,bc_cpu_mask,dev; } V={1,0,0};
static int g_prereset=0,g_bc_age_scratch=1,ready=1;
static unsigned alive=(1u<<10)-1,phase;
static uint64_t mem_diag_ns(void) {return clock_ns;}
#define slot_requires_retirement(s) 1
#define slot_wait_ready(f) ready
#define wait_fence(f) ready
#define slot_reset_descriptors(s) 1
#define vkUnmapMemory(d,m) do { assert(phase==0); phase=1; } while(0)
#define vkDestroyBuffer(d,b,p) do { assert(phase==1 && (alive&(1u<<(b)))); phase=2; } while(0)
#define vkFreeMemory(d,m,p) do {assert(phase==2); phase=0; alive&=~(1u<<(m));} while(0)
""" + core[start:end] + r"""
int main(void) {
    vksub_t slot={.fence=5,.nblk=10};
    g_slot_ready=5;
    for(int i=0;i<10;i++) slot.blk[i]=(scratch_blk){i,i,1,SCRATCH_BLOCK,0};
    assert(slot_recycle(&slot,NULL) && slot.nblk==10);
    assert(slot_recycle(&slot,NULL) && slot.blk[2].idle_since==10);
    clock_ns+=NX_BC_SCRATCH_IDLE_NS-1;
    slot.blk[2].used=1;
    assert(slot_recycle(&slot,NULL) && slot.nblk==10);
    clock_ns++;
    ready=0;
    assert(!slot_recycle(&slot,NULL) && slot.nblk==10);
    ready=1;
    assert(slot_recycle(&slot,NULL) && slot.nblk==9 && alive==1015);
    for(int i=0;i<10;i++) assert(slot_recycle(&slot,NULL));
    assert(slot.nblk==3 && alive==7);
    g_slot_ready=4;
    clock_ns+=NX_BC_SCRATCH_IDLE_NS;
    assert(slot_recycle(&slot,NULL) && slot.nblk==3);
    g_slot_ready=5;
    assert(slot_recycle(&slot,NULL) && slot.nblk==3);
    clock_ns+=NX_BC_SCRATCH_IDLE_NS;
    assert(slot_recycle(&slot,NULL) && slot.nblk==2 && alive==3);
    g_bc_low_ns=clock_ns;
    assert(slot_recycle(&slot,NULL) && slot.nblk==2);
    assert(!phase && !g_bc_scratch_bytes);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'scratch'
            subprocess.run(['cc','-Wall','-Wextra','-Werror','-std=c11','-I',SRC,
                            '-x','c','-','-o',exe],input=code,text=True,check=True)
            subprocess.run([exe],check=True)
