#pragma once
#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// Read-only devfreq telemetry: never modify a frequency or governor.
static inline uint64_t vk_sgpu_freq_read(const char *dir,const char *file) {
    char path[1024];
    int n=snprintf(path,sizeof path,"%s/%s",dir,file);
    if(n<0||(size_t)n>=sizeof path)return 0;
    FILE *f=fopen(path,"r");if(!f)return 0;
    // Unsigned scanf accepts a leading minus and can wrap into a small value.
    // Bound the decimal accumulation before multiplying; accept only digits
    // surrounded by whitespace and reject partial reads or I/O errors.
    const uint64_t limit=10000000000ull;
    uint64_t v=0;
    int c;
    do { c=fgetc(f); } while(c!=EOF&&isspace(c));
    int ok=c>='0'&&c<='9';
    while(c>='0'&&c<='9') {
        unsigned digit=(unsigned)(c-'0');
        if(v>(limit-digit)/10) {ok=0;break;}
        v=v*10+digit;c=fgetc(f);
    }
    while(ok&&c!=EOF&&isspace(c))c=fgetc(f);
    ok=ok&&c==EOF&&!ferror(f)&&v>0;
    fclose(f);return ok?v:0;
}
static inline int vk_sgpu_freq_find(const char *root,char *out,size_t cap) {
    DIR *d=opendir(root);if(!d)return 0;
    struct dirent *e;int found=0;
    while((e=readdir(d))){
        if(e->d_name[0]=='.')continue;
        char path[1024],link[1024],driver[1024];
        int n=snprintf(path,sizeof path,"%s/%s",root,e->d_name);
        if(n<0||(size_t)n>=sizeof path)continue;
        int sgpu=strstr(e->d_name,"sgpu")!=NULL;
        if(!sgpu){
            n=snprintf(link,sizeof link,"%s/device/driver",path);
            if(n<0||(size_t)n>=sizeof link)continue;
            ssize_t k=readlink(link,driver,sizeof driver-1);
            if(k<=0)continue;
            driver[k]=0;
            const char *name=strrchr(driver,'/');
            sgpu=!strcmp(name?name+1:driver,"sgpu");
        }
        if(!sgpu||!vk_sgpu_freq_read(path,"cur_freq"))continue;
        size_t len=strlen(path);
        if(len>=cap)continue;
        memcpy(out,path,len+1);found=1;break;
    }
    closedir(d);return found;
}
