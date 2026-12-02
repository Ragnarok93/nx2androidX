#pragma once
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// Read-only devfreq telemetry: never modify a frequency or governor.
static inline uint64_t vk_sgpu_freq_read(const char *dir,const char *file) {
    char path[1024], extra;
    int n=snprintf(path,sizeof path,"%s/%s",dir,file);
    if(n<0||(size_t)n>=sizeof path)return 0;
    FILE *f=fopen(path,"r");if(!f)return 0;
    unsigned long long v=0;
    int ok=fscanf(f,"%llu %c",&v,&extra)==1&&v>0&&v<=10000000000ull;
    fclose(f);return ok?(uint64_t)v:0;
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
