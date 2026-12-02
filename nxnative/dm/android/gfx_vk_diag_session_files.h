#pragma once
#include <errno.h>
#include <stdio.h>

// Keep the previous capture's files locally, outside the export allowlist.
// Never rotate game assets, saves or runtime/crash logs here.
static inline unsigned vk_diag_rotate_file(const char *root, const char *name) {
    char path[1024], old[1032];
    int n=snprintf(path,sizeof path,"%s/%s",root,name);
    if(n<0||(size_t)n>=sizeof path) return 1;
    int m=snprintf(old,sizeof old,"%s.prev",path);
    if(m<0||(size_t)m>=sizeof old) return 1;
    if(rename(path,old)==0 || errno==ENOENT) return 0;
    return 1;
}
static inline unsigned vk_diag_rotate_session(const char *root) {
    static const char *const names[]={
        "capture_meta.txt","scaling_frames.tsv","capture_timeline.tsv",
        "pass_dump_manifest.tsv","gpu_draw_inputs.tsv","surface_usage.tsv",
        "surface_samples.tsv","surface_samples.raw"
    };
    unsigned failed=0;
    for(unsigned i=0;i<sizeof names/sizeof names[0];++i)
        failed+=vk_diag_rotate_file(root,names[i]);
    char name[96];
    for(unsigned i=0;i<96;++i) {
        snprintf(name,sizeof name,"pass_%02u.ppm",i);
        failed+=vk_diag_rotate_file(root,name);
        snprintf(name,sizeof name,"pass_%02u.ppm.f32",i);
        failed+=vk_diag_rotate_file(root,name);
        snprintf(name,sizeof name,"pass_%02u.raw",i);
        failed+=vk_diag_rotate_file(root,name);
    }
    for(unsigned i=0;i<3;++i) {
        snprintf(name,sizeof name,"diagnostic-capture-%u/complete",i);
        failed+=vk_diag_rotate_file(root,name);
    }
    return failed;
}
