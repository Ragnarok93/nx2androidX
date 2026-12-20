// Host-only replay fixture. Python inserts the real capture writer and renderer types.
#include "gfx_vk_tsnc_snapshot.inc"
#include <stdio.h>
enum {VK_CONTENT_CPU=2};
static int g_var_now,g_sub_pass;
static uint64_t g_tex_frame,g_set_epoch,g_pd_capture_id;
static struct {unsigned draws,dispatches;} g_vkst;
static struct {FILE *usage; unsigned rows,dropped;} g_sc;
static __thread VkFormat vk_view_fmt=VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
static __thread VkImageSubresourceRange vk_view_range={VK_IMAGE_ASPECT_COLOR_BIT,0,9,0,1};
__thread VkComponentMapping vk_view_swizzle;
typedef struct {uint64_t key; uint32_t *spv; int nspv,set,world_r16;} vkshader_t;
static struct {int pass_open; vkshader_t *sh[2];} S;
/* PRODUCTION */
#include "gfx_vk_tsnc_live.inc"
static int mismatch;
int vk_tsnc_sampler_info(VkSampler sampler,VkSamplerCreateInfo *out) {
    *out=(VkSamplerCreateInfo){.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .maxLod=9,.minLod=mismatch && (uintptr_t)sampler==2};
    return 1;
}
static uint32_t shader[]={/* MODULE */};
void capture(const char *path,int mode){
    memset(&tsnc_live,0,sizeof tsnc_live);
    g_sc.usage=fopen(path,"w");
    assert(g_sc.usage);
/* HEADER */
    vkshader_t s={.key=123,.spv=shader,.nspv=sizeof shader/4,.set=1};
    S.sh[1]=&s;
    tex_t t={.d={.target=NVN_TEXTURE_TARGET_2D,.format=0x46,.width=256,.height=256,.depth=1,.levels=9}};
    nvn_tex_layout(&t.d,&t.L);
    t.mem=calloc(3,t.L.size);
    uint8_t *base=t.mem;
    for(int n=1;n<=2;n++){
        g_pd_capture_id=g_set_epoch=g_tex_frame=n;
        dirty=-100;
        mismatch=mode=='s';
        for (int r=0;r<2;r++){
            tsnc_live_start();
            for (uintptr_t j=1;j<=3;j++) {
                t.serial=j;
                t.mem=base+t.L.size*(j-1);
                if (mode=='t' && j==1) t.mem[nvn_tex_level_offset(&t.d,8)+4]=3;
                vkimg_t im={.native_bc_bytes=100000,.img=(VkImage)j,.layers=1,.d=1,
                    .levels=9,.samples=1,.target=t.d.target,.fmt=vk_view_fmt,.w=256,.h=256,
                    .packaged=1,.pkg_mem=t.mem,.pkg_len=t.L.size,.pkg_hash=pkg_hash(t.mem,t.L.size),
                    .pkg_complete_seq=1,.content_seq=1,.content_kind=VK_CONTENT_CPU,
                    .pkg_complete_serial=j,.pool=15,.off=(j-1)*t.L.size,.size=t.L.size,.pkg_span=&t,.pkg_stamp=4};
                if (mode=='a') im.off=0;
                if (mode=='w' && j==2) im.gpu_w=1;
                dmsv_bind b={.binding=j,.count=1,.dim=1,.desc=RD_SAMPLED};
                VkDescriptorImageInfo info={.imageView=(VkImageView)j,.sampler=(VkSampler)j};
                tsnc_live_binding(&b,&info,&im,&t);
            }
            tsnc_live_finish(&s);
        }
    }
    free(base);
    fclose(g_sc.usage);
}
