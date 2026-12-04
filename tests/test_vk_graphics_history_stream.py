"""Stream historical keys without retaining the file in anonymous memory."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class GraphicsHistoryStream(unittest.TestCase):
    def test_stream_migration_snapshot_and_partial_tail(self):
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "gfx_vk_graphics_history.h"
int main(int argc,char **argv){
    assert(argc==2);char path[512],old[512];
    snprintf(path,sizeof path,"%s/history",argv[1]);
    snprintf(old,sizeof old,"%s/legacy",argv[1]);
    uint32_t hdr[2]={123,4},keys[3]={11,22,33},out=0;size_t count;
    FILE *f=fopen(old,"wb");assert(f);
    assert(fwrite(hdr,sizeof hdr,1,f)==1&&fwrite(keys,4,3,f)==3);
    assert(fputc(99,f)!=EOF&&!fclose(f));
    f=vk_graphics_history_open(path,old,123,4,NULL,&count);
    assert(f&&count==3&&ftello(f)==20);
    int fd=dup(fileno(f));assert(fd>=0);
    assert(vk_graphics_history_read(fd,4,count,0,&out)&&out==11);
    assert(vk_graphics_history_read(fd,4,count,2,&out)&&out==33);
    assert(ftello(f)==20);
    uint32_t added=44;assert(fwrite(&added,4,1,f)==1&&!fflush(f));
    assert(!vk_graphics_history_read(fd,4,count,3,&out));
    assert(vk_graphics_history_read(fd,4,count,1,&out)&&out==22);
    assert(ftello(f)==24);
    close(fd);assert(!fclose(f));
    f=vk_graphics_history_open(path,old,123,4,NULL,&count);
    assert(f&&count==4&&ftello(f)==24);
    fd=dup(fileno(f));assert(fd>=0);
    assert(vk_graphics_history_read(fd,4,count,3,&out)&&out==44);
    assert(!vk_graphics_history_read(fd,0,count,0,&out));
    assert(!vk_graphics_history_read(fd,4,count,0,NULL));
    assert(!vk_graphics_history_read(fd,4,count,SIZE_MAX,&out));
    assert(!ftruncate(fileno(f),22));
    assert(!vk_graphics_history_read(fd,4,count,3,&out));
    close(fd);assert(!fclose(f));
    f=vk_graphics_history_open(path,old,123,4,NULL,&count);
    assert(f&&count==3&&ftello(f)==20);assert(!fclose(f));
    void *records=NULL;
    f=vk_graphics_history_open(path,old,123,4,&records,&count);
    assert(f&&count==3&&!memcmp(records,keys,sizeof keys));free(records);fclose(f);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe),d],check=True,timeout=10)
