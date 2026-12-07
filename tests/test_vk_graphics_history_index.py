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

    def test_transactional_compaction_preserves_open_reader(self):
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "gfx_vk_history_index.h"
int main(int argc,char **argv) {
    assert(argc==2);char path[512],other[512];
    snprintf(path,sizeof path,"%s/history",argv[1]);snprintf(other,sizeof other,"%s/other",argv[1]);
    uint32_t hdr[]={123,8};uint64_t keys[]={11,22,11,33,22,44,11,44};
    FILE *f=fopen(path,"w+b");assert(f);
    assert(fwrite(hdr,sizeof hdr,1,f)==1&&fwrite(keys,8,8,f)==8&&!fflush(f));
    vk_history_index x={0};assert(vk_history_index_init(&x,f,8,8));
    int reader=dup(fileno(f));assert(reader>=0);
    FILE *wrong=fopen(other,"w+b");assert(wrong&&!fclose(wrong));
    assert(!vk_history_compact(&x,f,other)&&x.count==8&&ftello(f)==72);
    FILE *next=vk_history_compact(&x,f,path);
    assert(next&&x.count==4&&ftello(next)==40);
    assert(!fclose(f));
    uint64_t k=0;assert(vk_history_read_at(reader,8,7,&k)&&k==44);close(reader);
    uint64_t batch[]={22,55,55,66,11};size_t n;
    assert(vk_history_append_unique(&x,next,batch,5,&n)&&n==2&&x.count==6);
    assert(!vk_history_compact(&x,next,path));
    uint64_t got[6],expect[]={11,22,33,44,55,66};
    assert(!fseeko(next,8,SEEK_SET)&&fread(got,8,6,next)==6&&!memcmp(got,expect,sizeof got));
    vk_history_index_free(&x);assert(!fclose(next));
    f=fopen(path,"r+b");assert(f&&!fseeko(f,0,SEEK_END));
    assert(vk_history_index_init(&x,f,8,8)&&x.count==6);
    assert(vk_history_append_unique(&x,f,batch,2,&n)&&!n);
    vk_history_index_free(&x);assert(!fclose(f));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe),d],check=True,timeout=10)
