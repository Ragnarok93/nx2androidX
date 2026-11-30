#pragma once
#include <stdint.h>

// Only the serialized presentation owner updates these CPU-side windows.
// The eight consecutive stages mirror PRESENT_STALL, not GPU execution.
enum { VK_PRESENT_CPU_STAGES=8 };
typedef struct {
    uint64_t first,last,calls,accepted;
    uint64_t ns[VK_PRESENT_CPU_STAGES],max_ns[VK_PRESENT_CPU_STAGES];
} vk_present_cpu_timing;

static inline int vk_present_cpu_timing_add(vk_present_cpu_timing *s,
        uint64_t source,const uint64_t t[VK_PRESENT_CPU_STAGES+1],int accepted) {
    if(!source || (s->last && source<s->last)) return 0;
    for(unsigned i=0;i<VK_PRESENT_CPU_STAGES;i++) if(t[i+1]<t[i]) return 0;
    if(!s->calls) s->first=source;
    s->last=source;
    ++s->calls;
    if(accepted) ++s->accepted;
    for(unsigned i=0;i<VK_PRESENT_CPU_STAGES;i++) {
        uint64_t n=t[i+1]-t[i];
        s->ns[i]+=n;
        if(n>s->max_ns[i])s->max_ns[i]=n;
    }
    return 1;
}

static inline vk_present_cpu_timing vk_present_cpu_timing_take(vk_present_cpu_timing *s) {
    vk_present_cpu_timing result=*s;
    *s=(vk_present_cpu_timing){0};
    return result;
}
