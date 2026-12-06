"""Run production NVN batch flattening with allocation counting and relocation checks."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class SubmissionBatch(unittest.TestCase):
    def test_batch_allocation_and_immutable_record_lifetime(self):
        source = (ROOT / "nxnative/dm/gfx/nvn/hle_nvn.c").read_text()
        start = source.index("static size_t rec_flat(")
        batch = source.index("static uint64_t *rec_copy_batch(", start)
        end = source.index("\n}", batch) + 2
        fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#define LOG(...) ((void)0)
enum {OP_END, OP_JUMP, OP_CALL, OP_TEST};
typedef struct {uint32_t op,size;} op_hdr;
static unsigned allocations,frees,fail_at;
static void *count_malloc(size_t n) {++allocations;return allocations==fail_at?NULL:malloc(n);}
static void count_free(void *p){if(p)++frees;free(p);}
#define malloc count_malloc
#define free count_free
''' + source[start:end] + r'''
static void hdr(uint64_t *p,uint32_t op,uint32_t len){op_hdr h={op,len};memcpy(p,&h,8);}
static void check_record(uint64_t *p,uint64_t value){op_hdr h;memcpy(&h,p,8);assert(h.op==OP_TEST&&h.size==24);assert(p[1]==(uintptr_t)(p+2)&&p[2]==value);}
int main(void){
    uint64_t leaf[4],jump[2],head[3],plain[4];hdr(leaf,OP_TEST,24);leaf[1]=(uintptr_t)(leaf+2);leaf[2]=0x1234;hdr(leaf+3,OP_END,8);
    hdr(jump,OP_JUMP,16);jump[1]=(uintptr_t)leaf;
    hdr(head,OP_CALL,16);head[1]=(uintptr_t)jump;hdr(head+2,OP_END,8);
    hdr(plain,OP_TEST,24);plain[1]=(uintptr_t)(plain+2);plain[2]=0x5678;hdr(plain+3,OP_END,8);
    uint64_t handles[128];for(int i=0;i<128;i++)handles[i]=(uintptr_t)(i%2?plain:head);
    size_t bytes;uint64_t *batch=rec_copy_batch(32,handles,&bytes);assert(batch&&bytes==32*32);
    for(int i=0;i<32;i++){uint64_t *p=(void *)(uintptr_t)batch[i];check_record(p,i%2?0x5678:0x1234);op_hdr e;memcpy(&e,p+3,8);assert(e.op==OP_END&&e.size==8);}
    assert(batch[0]!=batch[2]);leaf[2]=0;plain[2]=0;check_record((void *)(uintptr_t)batch[0],0x1234);check_record((void *)(uintptr_t)batch[1],0x5678);
    free(batch);assert(allocations==1&&frees==1);
    allocations=frees=0;batch=rec_copy_batch(128,handles,&bytes);assert(batch&&bytes==128*32);assert(allocations==2&&frees==1);free(batch);assert(frees==2);
    allocations=frees=0;batch=rec_copy_batch(0,NULL,&bytes);assert(batch&&bytes==0);free(batch);assert(allocations==1&&frees==1);
    allocations=frees=0;fail_at=2;assert(!rec_copy_batch(128,handles,&bytes)&&bytes==0);assert(allocations==2&&frees==1);
    allocations=frees=0;fail_at=1;assert(!rec_copy_batch(1,handles,&bytes)&&bytes==0);assert(allocations==1&&frees==0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "batch.c"
            src.write_text(fixture)
            exe = src.with_suffix("")
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=undefined", "-fno-sanitize-recover=all",
                            str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_replay_retirement_uses_single_owner(self):
        source = (ROOT / "nxnative/dm/gfx/nvn/hle_nvn.c").read_text()
        replay = source.split("static void *replay_main(void *arg) {",1)[1].split("uint64_t nvn_jobs_queued",1)[0]
        self.assertEqual(replay.count("free(prev.h);"), 3)
        self.assertNotIn("free((void *)(uintptr_t)prev.h", replay)
        self.assertIn("rec_copy_batch(n, (const uint64_t *)h, &bytes)", source)
