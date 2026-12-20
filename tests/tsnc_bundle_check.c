#include "gfx_vk_tsnc_bundle.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc,char **argv) {
    if (argc!=2) return 1;
    FILE *f=fopen(argv[1],"rb");
    if (!f || fseek(f,0,SEEK_END)) return 1;
    long n=ftell(f);
    if (n<=0 || n>128*1024*1024 || fseek(f,0,SEEK_SET)) return 1;
    uint8_t *data=malloc(n);
    if (!data || fread(data,1,n,f)!=(size_t)n) return 1;
    fclose(f);
    nx_tsnc_bundle b;
    if (!nx_tsnc_read(data,n,&b)) {
        fprintf(stderr,"Unsupported or malformed TSNC bundle\n");
        free(data);
        return 1;
    }
    printf("TSNC v%u FP%u, %llu latent bytes\n",b.version,b.fp16?16:32,(unsigned long long)b.latent_bytes);
    free(data);
    return 0;
}
