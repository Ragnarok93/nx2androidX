#include <assert.h>
#include <limits.h>
#include <stdint.h>
typedef struct { int minf, magf; } samp_par;
typedef uintptr_t VkSampler;
#define VK_NULL_HANDLE 0
#include "gfx_vk_sampler_registry.h"
int main(void) {
    vk_sparse_registry reg={.stride=sizeof(sreg_entry)};
    assert(!vk_sreg_find(&reg,INT_MAX));
    sreg_entry *entry=vk_sparse_slot(&reg,INT_MAX,1);
    assert(entry && !entry->ok && reg.pages.n==1);
    samp_par p={1,2};
    assert(vk_sreg_update(entry,&p));entry->cur.seq=1;entry->sampler=42;
    assert(!vk_sreg_update(entry,&p) && entry->sampler==42 && entry->cur.seq==1);
    for(int i=2;i<=5;i++) {
        p.minf=i; assert(vk_sreg_update(entry,&p));entry->cur.seq=i;
        assert(!entry->sampler);
    }
    assert(vk_sreg_find(&reg,INT_MAX)==entry);
    assert(vk_sreg_at(entry,0)->minf==5);
    assert(vk_sreg_at(entry,4)->minf==4);
    assert(vk_sreg_at(entry,3)->minf==3);
    assert(vk_sreg_at(entry,2)->minf==2);
    assert(vk_sreg_at(entry,1)->minf==1);
    assert(!vk_sreg_at(0,1) && !vk_sreg_find(&reg,INT_MAX-1));
    for(int i=1;i<=100;i++)assert(vk_sparse_slot(&reg,i*4096,1));
    assert(vk_sreg_find(&reg,INT_MAX)==entry && vk_sreg_at(entry,2)->minf==2);
    assert(reg.pages.n==101);
    // Long-lived commands can be submitted again after many rewrites.
    for(int i=6;i<=1024;i++) {
        p.minf=i; assert(vk_sreg_update(entry,&p)==1);entry->cur.seq=(uint64_t)i*2;
    }
    assert(entry->nold==1023 && entry->cap>=entry->nold);
    assert(vk_sreg_at(entry,1)->minf==1);
    assert(vk_sreg_at(entry,11)->minf==5);
    for(int i=6;i<1024;i++) {
        assert(vk_sreg_at(entry,(uint64_t)i*2)->minf==i);
        assert(vk_sreg_at(entry,(uint64_t)i*2+1)->minf==i);
    }
    assert(vk_sreg_at(entry,0)->minf==1024);
    assert(vk_sreg_at(entry,UINT64_MAX)->minf==1024);
    assert(vk_sreg_update(entry,&p)==0 && entry->nold==1023);
    sreg_entry late={0};
    assert(vk_sreg_update(&late,&p)==1);late.cur.seq=100;
    assert(!vk_sreg_at(&late,99));
    assert(vk_sreg_at(&late,100)->minf==1024);
    free(entry->old);
    nvn_hm_clear(&reg.pages,free);free(reg.pages.keys);free(reg.pages.vals);
    return 0;
}
