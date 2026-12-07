"""Exact writer-side graphics history deduplication, including legacy duplicates."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class GraphicsHistoryIndex(unittest.TestCase):
    def test_batches_restart_collision_and_budget(self):
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "gfx_vk_history_index.h"
int main(void) {
    FILE *f=tmpfile();assert(f);
    uint32_t hdr[2]={123,8};uint64_t a[]={11,22,11};
    assert(fwrite(hdr,sizeof hdr,1,f)==1&&fwrite(a,8,3,f)==3&&!fflush(f));
    vk_history_index x={0};assert(vk_history_index_init(&x,f,8,8));
    uint64_t b[]={11,33,33,44,22,55};size_t n=0;
    assert(vk_history_append_unique(&x,f,b,6,&n)&&n==3&&x.count==6);
    uint64_t c[]={44,66,77,88,99};assert(vk_history_append_unique(&x,f,c,5,&n)&&n==2&&x.count==8);
    assert(ftello(f)==72);
    vk_history_index_free(&x);assert(vk_history_index_init(&x,f,8,8));
    uint64_t d[]={66,77,1234};assert(vk_history_append_unique(&x,f,d,3,&n)&&!n&&x.count==8);
    uint64_t actual[8],expected[]={11,22,11,33,44,55,66,77};
    assert(!fseeko(f,8,SEEK_SET)&&fread(actual,8,8,f)==8&&!memcmp(actual,expected,sizeof actual));
    vk_history_index_free(&x);assert(!fclose(f));
    // Force a full fingerprint collision in an otherwise empty index.
    // A hash match with different bytes is not an identity match.
    f=tmpfile();assert(f);
    assert(fwrite(hdr,sizeof hdr,1,f)==1&&fwrite(a,8,1,f)==1&&!fflush(f));
    assert(vk_history_index_init(&x,f,8,8));
    memset(x.slots,0,x.capacity*sizeof *x.slots);
    uint64_t key=22,h=vk_history_hash(&key,8);
    x.slots[h&(x.capacity-1)]=(vk_history_slot){h,1};
    assert(vk_history_append_unique(&x,f,&key,1,&n)&&n==1&&x.count==2);
    assert(vk_history_append_unique(&x,f,&key,1,&n)&&n==0&&x.count==2);
    vk_history_index_free(&x);assert(!fclose(f));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_writer_owns_io_and_index(self):
        s=(A/'gfx_vk_exec.c').read_text()
        writer=s.split('static void *pipe_record_thread(void *arg) {',1)[1].split('static void pipe_record(',1)[0]
        self.assertLess(writer.index('FILE *f = g_prec; pthread_mutex_unlock(&g_precq_mu);'),
                        writer.index('vk_history_index_init('))
        self.assertIn('vk_history_append_unique(&history',writer)
        self.assertIn('vk_history_index_free(&history)',writer)
