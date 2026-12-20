#include "gfx_vk_tsnc_sample.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc,char **argv) {
    if (argc!=2 && argc!=3) return 1;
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
    // Intel test2.tsnc, SDK DecompressBlockBC1 golden pixels for the
    // first output map. Allow one code point for FP32 vs half evaluation.
    if (argc==3 && !strcmp(argv[2],"--intel")) {
        const uint32_t rgb[]={4288715642u,4285486869u,4286475306u,4285486609u,4289118922u,
                             4287333173u,4286013977u,4290365643u,4288386902u,4287992132u};
        int worst=0;
        for (unsigned i=0;i<10;i++) {
            float in[12],out[9];
            for (unsigned l=0;l<4;l++) {
                unsigned color[3];
                nx_tsnc_bc1(b.latent[l].mip[0].data,i,color);
                for (unsigned j=0;j<3;j++) in[l*3+j]=color[j]*(1.f/255.f);
            }
            nx_tsnc_decode(&b.model,in,out);
            for (unsigned j=0;j<3;j++) {
                int value=(int)(fminf(fmaxf(out[j],0.f),1.f)*255.f+0.5f);
                int diff=abs(value-(int)((rgb[i]>>(8*j))&255));
                if (diff>worst) worst=diff;
            }
        }
        printf("Intel BC1 golden pixels, max channel delta %d\n",worst);
        if (worst>1) return 1;
    }
    free(data);
    return 0;
}
