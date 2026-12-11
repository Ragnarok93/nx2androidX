// Idle Vulkan AHardwareBuffer reuse budget; never trims active pool storage.
// Inputs in KiB, output in bytes. Standalone so host tests exercise the same
// thresholds used on Android without a Vulkan SDK or device.
#ifndef NX2A_VK_POOL_PRESSURE_H
#define NX2A_VK_POOL_PRESSURE_H
#include <stdint.h>
#include <string.h>
#include <stdio.h>
// Distinguish an actual zero KiB sample from missing or malformed data.
// Reject signed values, overflow, and incorrect units before policy admission.
typedef struct { uint64_t available,total; unsigned seen,invalid; } vk_pool_meminfo;
static inline void vk_pool_meminfo_line(vk_pool_meminfo *s,const char *line) {
    unsigned bit; const char *p;
    if (!strncmp(line,"MemAvailable:",13)) { bit=1; p=line+13; }
    else if (!strncmp(line,"MemTotal:",9)) { bit=2; p=line+9; }
    else return;
    if(s->seen&bit){s->invalid=1;return;}
    s->seen|=bit;
    while(*p==' '||*p=='\t')++p;
    uint64_t n=0;
    if(*p<'0'||*p>'9'){s->invalid=1;return;}
    while(*p>='0'&&*p<='9') {
        unsigned digit=(unsigned)(*p++-'0');
        if(n>(UINT64_MAX-digit)/10){s->invalid=1;return;}
        n=n*10+digit;
    }
    if(*p!=' '&&*p!='\t'){s->invalid=1;return;}
    while(*p==' '||*p=='\t')++p;
    if(strncmp(p,"kB",2)){s->invalid=1;return;}
    p+=2;while(*p==' '||*p=='\t'||*p=='\n'||*p=='\r')++p;
    if(*p){s->invalid=1;return;}
    if(bit==1)s->available=n;else s->total=n;
}
static inline int vk_pool_meminfo_valid(const vk_pool_meminfo *s) {
    return s->seen==3&&!s->invalid&&s->total&&s->available<=s->total;
}
// Both the periodic monitor and reservation worker use the same validity
// policy. Do not let a malformed or incomplete refresh authorize growth.
static inline int vk_pool_meminfo_read(FILE *f,vk_pool_meminfo *s) {
    *s=(vk_pool_meminfo){0};
    if (!f) return 0;
    char line[192];
    while (fgets(line,sizeof line,f)) {
        // A partial line must never authorize growth; keep scanning after
        // both keys so duplicate records cannot evade validation.
        if (!strchr(line,'\n') && !feof(f)) {s->invalid=1;break;}
        vk_pool_meminfo_line(s,line);
        if (s->invalid) break;
    }
    return !ferror(f)&&vk_pool_meminfo_valid(s);
}
static inline uint64_t vk_pool_reuse_budget_bytes(uint64_t available_kb, uint64_t total_kb) {
    const uint64_t full = 384ull << 20;
    if (!total_kb) return full;
    uint64_t low = total_kb / 5, critical = total_kb / 8;
    if (low < (512ull << 10)) low = 512ull << 10;
    if (low > (1536ull << 10)) low = 1536ull << 10;
    if (critical < (384ull << 10)) critical = 384ull << 10;
    if (critical > (1024ull << 10)) critical = 1024ull << 10;
    if (available_kb < critical) return 0;
    if (available_kb < low) return 64ull << 20;
    return full;
}
// Tighten immediately; relax only after three consecutive observations
// clear the recovery margin. Otherwise a refilled cache can itself trigger
// the next pressure trim (especially near the 64/384 MiB boundary).
typedef struct { uint64_t candidate; unsigned count; } vk_pool_recovery;
static inline uint64_t vk_pool_reuse_budget_update(vk_pool_recovery *s,
        uint64_t prior,uint64_t available_kb,uint64_t total_kb) {
    if (!total_kb) { s->count=0; s->candidate=0; return prior; }
    uint64_t wanted=vk_pool_reuse_budget_bytes(available_kb,total_kb);
    if(wanted<=prior){s->count=0;s->candidate=0;return wanted;}
    // Reserve headroom for the additional idle buffers before admitting them.
    const uint64_t margin_kb = 320ull << 10;
    uint64_t recovery_kb = available_kb > margin_kb ? available_kb - margin_kb : 0;
    wanted = vk_pool_reuse_budget_bytes(recovery_kb,total_kb);
    if (wanted<=prior) { s->count=0; s->candidate=0; return prior; }
    if(s->candidate!=wanted){s->candidate=wanted;s->count=0;}
    if(++s->count<3)return prior;
    s->count=0;s->candidate=0;return wanted;
}
#endif
