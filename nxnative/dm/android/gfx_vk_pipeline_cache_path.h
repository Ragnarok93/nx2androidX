#ifndef NX2A_VK_PIPELINE_CACHE_PATH_H
#define NX2A_VK_PIPELINE_CACHE_PATH_H
#include <stdint.h>
#include <stdio.h>
static inline int pcache_keyed_path(char *out,size_t size,const char *dir,const uint8_t digest[32]) {
    static const char hex[]="0123456789abcdef";
    char key[65];
    for(unsigned i=0;i<32;i++) { key[2*i]=hex[digest[i]>>4];key[2*i+1]=hex[digest[i]&15]; }
    key[64]=0;
    int n=dir && *dir ? snprintf(out,size,"%s/vk_pipeline_cache.%s.bin",dir,key) : -1;
    if(n>=0 && (size_t)n<size)return 1;
    if(size)out[0]=0;
    return 0;
}
#endif
