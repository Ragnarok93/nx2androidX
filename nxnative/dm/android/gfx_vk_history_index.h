#ifndef NX2A_VK_HISTORY_INDEX_H
#define NX2A_VK_HISTORY_INDEX_H
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// Writer-owned exact record index. Hashes accelerate comparisons, never
// replace them. Only ordinal/hash metadata is resident; keys stay on disk.
typedef struct { uint64_t hash; size_t ordinal; } vk_history_slot;
typedef struct {
    vk_history_slot *slots;
    unsigned char *scratch;
    size_t count,max,capacity;
    unsigned stride;
} vk_history_index;
static inline void vk_history_index_free(vk_history_index *x) {
    free(x->slots);free(x->scratch);*x=(vk_history_index){0};
}
static inline uint64_t vk_history_hash(const void *record,unsigned stride) {
    const unsigned char *p=record;uint64_t h=UINT64_C(14695981039346656037);
    for(unsigned i=0;i<stride;i++)h=(h^p[i])*UINT64_C(1099511628211);
    h^=h>>33;h*=UINT64_C(0xff51afd7ed558ccd);return h^(h>>33);
}
static inline int vk_history_read_at(int fd,unsigned stride,size_t i,void *out) {
    off_t off=(off_t)(8+i*(size_t)stride);unsigned char *p=out;size_t left=stride;
    while(left) {
        ssize_t n=pread(fd,p,left,off);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)return 0;
        p+=n;off+=n;left-=(size_t)n;
    }
    return 1;
}
// 1 = exact match, 0 = empty slot, -1 = I/O failure. Pending ordinals
// refer to the compacted prefix of the current batch, not buffered disk data.
static inline int vk_history_find(vk_history_index *x,int fd,const void *record,
        uint64_t hash,const unsigned char *batch,size_t pending,size_t *slot) {
    size_t i=(size_t)hash&(x->capacity-1);
    for(size_t probe=0;probe<x->capacity;probe++,i=(i+1)&(x->capacity-1)) {
        vk_history_slot *s=&x->slots[i];
        if(!s->ordinal){*slot=i;return 0;}
        if(s->hash!=hash)continue;
        size_t ordinal=s->ordinal-1;const void *other;
        if(ordinal<x->count) {
            if(!vk_history_read_at(fd,x->stride,ordinal,x->scratch))return -1;
            other=x->scratch;
        } else {
            if(!batch || ordinal-x->count>=pending)return -1;
            other=batch+(ordinal-x->count)*(size_t)x->stride;
        }
        if(!memcmp(record,other,x->stride))return 1;
    }
    return -1;
}
static inline int vk_history_index_init(vk_history_index *x,FILE *f,unsigned stride,size_t max) {
    struct stat st;
    if(!f || !stride || !max || max>(1u<<20) || max>(64u<<20)/stride ||
        fstat(fileno(f),&st) || st.st_size<8 || (uint64_t)(st.st_size-8)%stride ||
        (uint64_t)(st.st_size-8)/stride>max || ftello(f)!=st.st_size)return 0;
    x->stride=stride;x->max=max;x->count=(size_t)(st.st_size-8)/stride;
    x->capacity=2;while(x->capacity<2*max)x->capacity*=2;
    x->slots=calloc(x->capacity,sizeof *x->slots);x->scratch=malloc(stride);
    unsigned char *record=malloc(stride);
    if(!x->slots || !x->scratch || !record)goto fail;
    for(size_t i=0;i<x->count;i++) {
        if(!vk_history_read_at(fileno(f),stride,i,record))goto fail;
        uint64_t h=vk_history_hash(record,stride);size_t slot;
        int found=vk_history_find(x,fileno(f),record,h,NULL,0,&slot);
        if(found<0)goto fail;
        if(!found)x->slots[slot]=(vk_history_slot){h,i+1};
    }
    free(record);return 1;
fail:
    free(record);vk_history_index_free(x);return 0;
}
// Compact each queue batch in place, append at most the validated file
// budget, and never read buffered writes through a second descriptor.
// An error invalidates the index; the caller disables history recording.
static inline int vk_history_append_unique(vk_history_index *x,FILE *f,void *records,
        size_t n,size_t *written) {
    unsigned char *b=records;size_t accepted=0;*written=0;
    for(size_t i=0;i<n && x->count+accepted<x->max;i++) {
        unsigned char *r=b+i*(size_t)x->stride;size_t slot;
        uint64_t h=vk_history_hash(r,x->stride);
        int found=vk_history_find(x,fileno(f),r,h,b,accepted,&slot);
        if(found<0)return 0;
        if(found)continue;
        memmove(b+accepted*(size_t)x->stride,r,x->stride);
        x->slots[slot]=(vk_history_slot){h,x->count+accepted+1};accepted++;
    }
    if(accepted && (fwrite(b,x->stride,accepted,f)!=accepted || fflush(f)))return 0;
    x->count+=accepted;*written=accepted;return 1;
}
// Rewrite only first occurrences, in original order. The old descriptor
// remains valid for the current prewarm snapshot after atomic rename.
// NULL means no change (including failure); the old index stays usable.
static inline FILE *vk_history_compact(vk_history_index *x,FILE *old,const char *path) {
    if(!x->slots || !x->count || !old || !path || !*path)return NULL;
    size_t unique=0;
    for(size_t i=0;i<x->capacity;i++)if(x->slots[i].ordinal)unique++;
    if(unique>=x->count)return NULL;
    struct stat before,current;
    if(fstat(fileno(old),&before) || stat(path,&current) ||
        before.st_dev!=current.st_dev || before.st_ino!=current.st_ino ||
        before.st_size!=(off_t)(8+x->count*(size_t)x->stride) ||
        ftello(old)!=before.st_size)return NULL;
    uint32_t *rank=calloc(x->count,sizeof *rank);
    if(!rank)return NULL;
    for(size_t i=0;i<x->capacity;i++)if(x->slots[i].ordinal)
        rank[x->slots[i].ordinal-1]=1;
    char tmp[1100];int len=snprintf(tmp,sizeof tmp,"%s.compact.XXXXXX",path);
    if(len<0 || (size_t)len>=sizeof tmp){free(rank);return NULL;}
    int fd=mkstemp(tmp);
    if(fd<0){free(rank);return NULL;}
    FILE *f=fdopen(fd,"w+b");
    if(!f){close(fd);unlink(tmp);free(rank);return NULL;}
    uint32_t hdr[2];ssize_t got;
    do {got=pread(fileno(old),hdr,sizeof hdr,0);} while(got<0&&errno==EINTR);
    int ok=got==(ssize_t)sizeof hdr && hdr[1]==x->stride && fwrite(hdr,sizeof hdr,1,f)==1;
    uint32_t kept=0;
    for(size_t i=0;ok&&i<x->count;i++)if(rank[i]) {
        rank[i]=++kept;
        ok=vk_history_read_at(fileno(old),x->stride,i,x->scratch) &&
            fwrite(x->scratch,x->stride,1,f)==1;
    }
    if(!ok || kept!=unique || fflush(f) || fsync(fd) ||
        stat(path,&current) || before.st_dev!=current.st_dev ||
        before.st_ino!=current.st_ino || before.st_size!=current.st_size ||
        rename(tmp,path)) {
        fclose(f);unlink(tmp);free(rank);return NULL;
    }
    // Only after publication change index ordinals to refer to the new inode.
    for(size_t i=0;i<x->capacity;i++)if(x->slots[i].ordinal)
        x->slots[i].ordinal=rank[x->slots[i].ordinal-1];
    x->count=kept;free(rank);return f;
}
#endif
