"""Batched resource retirement preserves eligible FIFO order and pool charges."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class RetirePrefix(unittest.TestCase):
    def test_bounded_ready_prefix(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_retire_queue.h"
int main(void){unsigned cases=0,old_locks=0,new_locks=0;
for(unsigned n=0;n<=128;n++)for(unsigned ready=0;ready<=n;ready++)for(unsigned limit=0;limit<=65;limit++){
    vk_retire_queue q={0};vk_retire_entry entries[129]={0};
    for(unsigned i=0;i<n;i++){vk_retire_begin(&q,i+1);entries[i].kind=(int)i;entries[i].pool_bytes=4096;vk_retire_push(&q,&entries[i]);}
    unsigned expect=ready<limit?ready:limit;
    vk_retire_entry *list=vk_retire_pop_prefix(&q,ready,limit);
    for(unsigned i=0;i<expect;i++){assert(list==&entries[i]&&list->fence==i+1&&list->pool_bytes==4096);list=list->next;}
    assert(!list);assert(q.head==(expect<n?&entries[expect]:NULL));assert(q.tail==(expect<n?&entries[n-1]:NULL));assert(q.fence==n);
    vk_retire_begin(&q,n+1);vk_retire_push(&q,&entries[n]);
    for(unsigned i=expect;i<=n;i++)assert(vk_retire_pop(&q,n+1)==&entries[i]);
    assert(!q.head&&!q.tail);cases++;
    if(expect){old_locks+=expect;new_locks++;}
}
printf("%u bounded FIFO prefix cases PASS; %u vs %u synthetic ready-prefix lock acquisitions\n",cases,old_locks,new_locks);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
