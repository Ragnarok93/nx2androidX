"""Read retired NVN timestamp queries in one availability-aware batch."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
CORE=ROOT/'nxnative/dm/android/gfx_vk_core.c'

class CounterBatch(unittest.TestCase):
    def test_retired_query_prefix_and_individual_availability(self):
        source=CORE.read_text()
        start=source.index('typedef struct { uint64_t ticks, ready; } counter_query_result;')
        body=source[start:source.index('static void guest_completion_publish(',start)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "gfx_vk_replay_spans.h"
enum { CQ=64, VK_SUCCESS=0, VK_NOT_READY=1, VK_ERROR_OUT_OF_HOST_MEMORY=-1,
    VK_QUERY_RESULT_64_BIT=1, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT=4 };
typedef int VkResult;
typedef struct { int slot,ncq; } cpend;
static struct { int dev;unsigned timestamp_bits; } V={1,64};
static int g_cq=2;
static unsigned calls,batches,mode;
static VkResult vkGetQueryPoolResults(int dev,int pool,uint32_t first,uint32_t count,size_t size,void *data,uint64_t stride,unsigned flags) {
    assert(dev==1 && pool==2 && first>=128 && first+count<=192);
    ++calls;
    if(flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) {
        ++batches;
        assert(stride==16 && size==count*stride);
        if(mode==2) return VK_ERROR_OUT_OF_HOST_MEMORY;
        uint64_t *rows=data;
        for(unsigned i=0;i<count;i++) {
            rows[2*i]=first+i==130?999:10*(first+i-127);
            rows[2*i+1]=mode==1 && first+i==129 ? 0:1;
        }
        return mode==1?VK_NOT_READY:VK_SUCCESS;
    }
    assert(count==1 && size==8 && stride==8 && flags==VK_QUERY_RESULT_64_BIT);
    if(mode==1 && first==129)return VK_NOT_READY;
    *(uint64_t*)data=first==130?999:10*(first-127);
    return VK_SUCCESS;
}
'''+body+r'''
static uint64_t read_ticks(const cpend *c,int q,uint64_t end,const counter_query_result *rows,int batch){
    uint64_t age;
    return counter_retired_age(c,q,end,end!=0,rows,batch,&age)?end-age:0;
}
int main(void) {
    cpend c={2,64};
    counter_query_result rows[CQ]={0};
    int have=counter_read_retired(&c,700,rows);
    for(int i=0;i<64;i++) {
        uint64_t t=read_ticks(&c,128+i,700,rows,have);
        assert(t==(i==2?0:(uint64_t)10*(i+1)));
    }
    assert(calls==1 && batches==1);
    mode=1;calls=batches=0;
    have=counter_read_retired(&c,700,rows);
    assert(read_ticks(&c,128,700,rows,have)==10);
    assert(!read_ticks(&c,129,700,rows,have));
    assert(!read_ticks(&c,130,700,rows,have));
    assert(!read_ticks(&c,127,700,rows,have));
    assert(!read_ticks(&c,192,700,rows,have));
    assert(!read_ticks(&c,-1,700,rows,have));
    assert(calls==1 && batches==1);
    mode=2;calls=batches=0;
    have=counter_read_retired(&c,700,rows);
    assert(!have && read_ticks(&c,128,700,rows,have)==10 && calls==2);
    c.slot=-1;calls=0;
    assert(!counter_read_retired(&c,700,rows));
    assert(!read_ticks(&c,128,700,rows,0) && !calls);
    c.slot=2;c.ncq=0;
    assert(!counter_read_retired(&c,700,rows));
    assert(!read_ticks(&c,128,700,rows,0) && !calls);
    c.ncq=64;
    assert(!counter_read_retired(&c,0,rows));
    assert(!read_ticks(&c,128,0,rows,0) && !calls);
    // Same valid-bit wrap, including a valid timestamp of zero.
    V.timestamp_bits=8;uint64_t age=0;rows[0]=(counter_query_result){250,1};
    assert(counter_retired_age(&c,128,4,1,rows,1,&age)&&age==10);
    assert(counter_retired_age(&c,128,0,1,rows,1,&age)&&age==6);
    rows[0].ticks=0;assert(counter_retired_age(&c,128,4,1,rows,1,&age)&&age==4);
    rows[0].ticks=5;assert(!counter_retired_age(&c,128,4,1,rows,1,&age));
    rows[0].ready=0;assert(!counter_retired_age(&c,128,4,1,rows,1,&age));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(CORE.parent),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
