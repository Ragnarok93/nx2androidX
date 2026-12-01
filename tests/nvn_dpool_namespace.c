#include <assert.h>
#include <limits.h>
#include "nvn_dpool_namespace.h"
int main(void) {
    nvn_dpool_namespace ns={0};
    int pools[40]={0};
    assert(nvn_dpool_ns_base(&ns,&pools[0])==-1);
    for(int i=0;i<40;i++) {
        assert(nvn_dpool_ns_init(&ns,&pools[i],257)==i*512);
        assert(nvn_dpool_ns_id(&ns,&pools[i],256)==i*512+256);
        assert(nvn_dpool_ns_id(&ns,&pools[i],257)==-1);
        assert(nvn_dpool_ns_id(&ns,&pools[i],-1)==-1);
    }
    assert(ns.n==40 && ns.next==20480);
    int old=nvn_dpool_ns_base(&ns,&pools[5]);
    uint64_t recorded=nvn_dpool_token(old);
    nvn_dpool_ns_finish(&ns,&pools[5]);
    assert(nvn_dpool_ns_base(&ns,&pools[5])==-1 && ns.n==39);
    assert(nvn_dpool_ns_init(&ns,&pools[5],10)==20480);
    assert(nvn_dpool_ns_base(&ns,&pools[5])!=old && ns.n==40);
    assert((recorded&NVN_DPOOL_TOKEN) && nvn_dpool_token_base(recorded)==old);
    assert(nvn_dpool_token_base(nvn_dpool_token(-1))==-1);
    assert(nvn_dpool_token_base(nvn_dpool_token(INT_MAX))==INT_MAX);
    assert(nvn_dpool_ns_init(&ns,&pools[5],1024)==20736 && ns.n==40);
    assert(nvn_dpool_ns_init(&ns,0,1)==-1);
    assert(nvn_dpool_ns_init(&ns,&pools[5],0)==-1);
    assert(nvn_dpool_ns_base(&ns,&pools[5])==20736);
    ns.next=(uint64_t)INT_MAX-255;
    assert(nvn_dpool_ns_init(&ns,&pools[0],256)==INT_MAX-255);
    assert(nvn_dpool_ns_id(&ns,&pools[0],255)==INT_MAX);
    assert(nvn_dpool_ns_init(&ns,&pools[1],1)==-1);
    assert(nvn_dpool_ns_base(&ns,&pools[1])==512);
    free(ns.entries);
    return 0;
}
