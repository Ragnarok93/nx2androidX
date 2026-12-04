#ifndef NX2A_VK_GRAPHICS_HISTORY_H
#define NX2A_VK_GRAPHICS_HISTORY_H
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// Preserve the previous PPE2 file format. Keep complete records, trim a
// partial final record, and migrate legacy game-directory history once.
// A read/allocation failure never truncates a valid history.
static inline FILE *vk_graphics_history_open(const char *path,const char *legacy,
        uint32_t magic,uint32_t stride,void **records,size_t *count) {
    const uint32_t hdr[2]={magic,stride}; uint32_t got[2];
    if (records) *records=NULL;
    *count=0;
    if (!path || !*path || !stride) return NULL;
    FILE *f=fopen(path,"r+b"), *source=NULL; int existing=f!=NULL, valid=0;
    if (!f && errno!=ENOENT) return NULL;
    if (!f && legacy && *legacy && strcmp(path,legacy)) {
        f=fopen(legacy,"rb");
        if (!f && errno!=ENOENT) return NULL;
    }
    if (f) {
        struct stat st;
        if (fstat(fileno(f),&st) || st.st_size<0) goto fail;
        valid=fread(got,sizeof got,1,f)==1 && !memcmp(got,hdr,sizeof got);
        if (ferror(f)) goto fail;
        if (valid) {
            uint64_t bytes=(uint64_t)st.st_size-sizeof hdr;
            // Avoid unbounded allocations from a malformed or huge history.
            if (bytes>(64u<<20)) goto fail;
            size_t n=(size_t)(bytes/stride);
            if (n && records) {
                *records=malloc(n*(size_t)stride);
                if (!*records || fread(*records,stride,n,f)!=n) goto fail;
            }
            *count=n;
            if (existing) {
                off_t end=(off_t)(sizeof hdr+n*(size_t)stride);
                if (st.st_size!=end && ftruncate(fileno(f),end)) goto fail;
                if (fseeko(f,end,SEEK_SET)) goto fail;
                return f;
            }
        }
        if (valid && !records && *count) source=f; // stream legacy payload during migration
        else fclose(f);
        f=NULL;
    }
    // Create or migrate atomically rather than truncating the only copy.
    char tmp[1100]; int len=snprintf(tmp,sizeof tmp,"%s.tmp.XXXXXX",path);
    if (len<0 || (size_t)len>=sizeof tmp) goto fail;
    int fd=mkstemp(tmp);
    if (fd<0) goto fail;
    f=fdopen(fd,"w+b");
    if (!f) { close(fd); unlink(tmp); goto fail; }
    int ok=fwrite(hdr,sizeof hdr,1,f)==1;
    if (ok && records && *count) ok=fwrite(*records,stride,*count,f)==*count;
    if (ok && source) {
        unsigned char block[16384];
        size_t left=*count*(size_t)stride;
        while (left) {
            size_t n=left<sizeof block?left:sizeof block;
            if (fread(block,1,n,source)!=n || fwrite(block,1,n,f)!=n) {ok=0;break;}
            left-=n;
        }
    }
    if (source) {fclose(source);source=NULL;}
    if (!ok || fflush(f) || fsync(fd) || rename(tmp,path)) {
        unlink(tmp); goto fail;
    }
    return f;
fail:
    if (source) fclose(source);
    if (f) fclose(f);
    if (records) {free(*records); *records=NULL;}
    *count=0;
    return NULL;
}

// The append writer and prewarm reader share an inode, not a file position.
// Bound reads to the original validated count; later appends are not inputs.
static inline int vk_graphics_history_read(int fd,uint32_t stride,size_t count,
        size_t index,void *record) {
    if (fd<0 || !stride || !record || index>=count ||
        count>(64u<<20)/stride) return 0;
    off_t off=(off_t)(2*sizeof(uint32_t)+index*(size_t)stride);
    unsigned char *p=record;size_t left=stride;
    while (left) {
        ssize_t n=pread(fd,p,left,off);
        if (n<0&&errno==EINTR) continue;
        if (n<=0) return 0;
        p+=n;off+=n;left-=(size_t)n;
    }
    return 1;
}
#endif
