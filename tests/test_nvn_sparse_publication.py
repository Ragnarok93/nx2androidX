"""Exercise the production sparse mapping function with injected OS failures."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class SparsePublication(unittest.TestCase):
    def test_failed_host_mapping_preserves_page_table(self):
        src = (ROOT/'nxnative/dm/gfx/nvn/hle_nvn.c').read_text()
        start = src.index('static int vpool_map(')
        end = src.index('\n}', start) + 2
        fixture = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include <assert.h>
#include <errno.h>
#define __ANDROID__ 1
#define LOG(...) ((void)0)
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_ANON 1
#define MAP_PRIVATE 2
#define MAP_FIXED 4
#define MAP_FAILED ((void*)-1)
#define VM_FLAGS_FIXED 1
#define VM_FLAGS_OVERWRITE 2
#define VM_INHERIT_NONE 0
#define FALSE 0
#define KERN_SUCCESS 0
#define KERN_NOT_SUPPORTED 1
typedef uintptr_t vm_address_t;
typedef int vm_prot_t;
typedef int kern_return_t;
typedef struct { uint8_t *mem; uint64_t size; } pool_t;
typedef struct { const pool_t *phys; int64_t poff,voff; uint64_t size; } map_req;
struct vpool { const pool_t *pool; uint8_t *base; uint64_t len,size,top; int nrun; const uint8_t *published; unsigned changes; };
static int remap_result, unmap_fail, wrong_address, runs;
static int getpagesize(void) { return 4096; }
static int mach_task_self(void) { return 0; }
static void vpt_set(struct vpool *v,uint64_t off,uint64_t n,const uint8_t *p) { (void)off; (void)n; v->published=p; v->changes++; }
static void vrun_set(struct vpool *v,uint64_t lo,uint64_t hi,int mapped) { (void)v; (void)lo; (void)hi; runs += mapped ? 1 : -1; }
static void *mmap(void *p,size_t n,int prot,int flags,int fd,int off) { (void)n; (void)prot; (void)flags; (void)fd; (void)off; return unmap_fail ? MAP_FAILED : p; }
static int mprotect(void *p,size_t n,int prot) { (void)p; (void)n; (void)prot; return 0; }
static int vm_remap(int task,vm_address_t *to,uint64_t n,int a,int b,int c,vm_address_t from,int d,vm_prot_t *cur,vm_prot_t *max,int e) {
    (void)task; (void)n; (void)a; (void)b; (void)c; (void)from; (void)d; (void)cur; (void)max; (void)e;
    if(wrong_address) *to+=4096;
    return remap_result;
}
'''
        cases = r'''
int main(void) {
    static _Alignas(4096) uint8_t base[8192], physical[8192], prior[4096];
    pool_t phys={physical,sizeof physical};
    struct vpool v={.base=base,.size=8192,.len=8192,.published=prior};
    map_req r={&phys,0,0,4096};
    remap_result=2;
    assert(!vpool_map(&v,&r)); assert(v.published==prior && v.changes==0 && runs==0);
    remap_result=0; wrong_address=1;
    assert(!vpool_map(&v,&r)); assert(v.published==prior && v.changes==0 && runs==0);
    wrong_address=0;
    assert(vpool_map(&v,&r)); assert(v.published==physical && v.changes==1 && runs==1);
    r.phys=0; unmap_fail=1;
    assert(!vpool_map(&v,&r)); assert(v.published==physical && v.changes==1 && runs==1);
    unmap_fail=0;
    assert(vpool_map(&v,&r)); assert(!v.published && v.changes==2 && runs==0);
    r.phys=&phys; remap_result=KERN_NOT_SUPPORTED;
    assert(vpool_map(&v,&r)); assert(v.published==physical && v.changes==3 && runs==0);
    v.len=4096; r.voff=4096; r.poff=4096;
    assert(vpool_map(&v,&r)); assert(v.published==physical+4096 && v.changes==4 && runs==0);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(fixture + src[start:end] + cases)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
