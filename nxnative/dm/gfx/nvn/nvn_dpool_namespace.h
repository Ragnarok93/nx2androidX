#ifndef NVN_DPOOL_NAMESPACE_H
#define NVN_DPOOL_NAMESPACE_H
#include <stdint.h>
#include <stdlib.h>
#include <limits.h>

typedef struct { const void *pool; int base, count; } nvn_dpool_entry;
typedef struct {
    nvn_dpool_entry *entries;
    size_t n, cap;
    uint64_t next;
} nvn_dpool_namespace;

// Callers serialize all operations. Namespace IDs are never recycled: an
// immutable command recording can still refer to a retired incarnation.
static inline size_t nvn_dpool_ns_find(const nvn_dpool_namespace *ns,const void *pool) {
    size_t i=0;
    while(i<ns->n && ns->entries[i].pool!=pool) ++i;
    return i;
}
static inline int nvn_dpool_ns_init(nvn_dpool_namespace *ns,const void *pool,int count) {
    if (!pool || count<=0 || ns->next>(uint64_t)INT_MAX) return -1;
    uint64_t span=((uint64_t)count+255u)&~UINT64_C(255);
    if (span>(uint64_t)INT_MAX+1-ns->next) return -1;
    size_t i=nvn_dpool_ns_find(ns,pool);
    if(i==ns->n && ns->n==ns->cap) {
        if(ns->cap>SIZE_MAX/2/sizeof(*ns->entries)) return -1;
        size_t cap=ns->cap?ns->cap*2:16;
        nvn_dpool_entry *p=realloc(ns->entries,cap*sizeof(*p));
        if(!p) return -1;
        ns->entries=p;ns->cap=cap;
    }
    int base=(int)ns->next;
    ns->entries[i]=(nvn_dpool_entry){pool,base,count};
    if(i==ns->n) ++ns->n;
    ns->next+=span;
    return base;
}
static inline int nvn_dpool_ns_base(const nvn_dpool_namespace *ns,const void *pool) {
    size_t i=nvn_dpool_ns_find(ns,pool);
    return i<ns->n?ns->entries[i].base:-1;
}
static inline int nvn_dpool_ns_id(const nvn_dpool_namespace *ns,const void *pool,int id) {
    size_t i=nvn_dpool_ns_find(ns,pool);
    return i<ns->n && id>=0 && id<ns->entries[i].count?ns->entries[i].base+id:-1;
}
static inline void nvn_dpool_ns_finish(nvn_dpool_namespace *ns,const void *pool) {
    size_t i=nvn_dpool_ns_find(ns,pool);
    if(i<ns->n) ns->entries[i]=ns->entries[--ns->n];
}
// Encoded only in the private host command record. The top bit cannot
// overlap a normal guest pointer in the supported 64-bit address space.
#define NVN_DPOOL_TOKEN (UINT64_C(1)<<63)
static inline uint64_t nvn_dpool_token(int base) {
    return NVN_DPOOL_TOKEN | (uint32_t)base;
}
static inline int nvn_dpool_token_base(uint64_t word) {
    uint32_t b=(uint32_t)word;
    return b<=INT_MAX?(int)b:-1;
}
#endif
