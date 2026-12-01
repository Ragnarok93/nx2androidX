#ifndef DM_BOTW_FRACTIONAL_CLOCK_H
#define DM_BOTW_FRACTIONAL_CLOCK_H
#include "zelda_elapsed_policy.h"
#include <stdio.h>

// The offline plan and host must agree on every timing instruction and the
// auxiliary page. No build-ID-only activation and no writes to sealed code.
#define DM_BOTW_V190 "cd57b23fa4bbad65803d9788c01821ee"
#define DM_BOTW_V160 "8e9978d50bdd20b4c8395a106c27ffde"
#define DM_BOTW_AUX 0x1000u
#define DM_BOTW_INVERSE 0x1dad0e0u

// The existing .cuts.tsv receipt declares the contract without changing
// global fixups metadata. A partial or duplicate declaration is invalid.
static inline int dm_botw_receipt(FILE *file, const char *build) {
    int mode = !strcmp(build, DM_BOTW_V190) ? 190 : !strcmp(build, DM_BOTW_V160) ? 160 : 0;
    if (!mode || !file) return 0;
    char line[512]; unsigned n=0, expected=mode==190 ? 18u : 13u;
    const char *marker="\tBOTW verified fractional clock plan\n";
    while (fgets(line, sizeof line, file)) {
        char *p=strstr(line,marker);
        if (p && !strcmp(p,marker) && ++n>expected) return -1;
    }
    if (ferror(file)) return -1;
    return n==0 ? 0 : n==expected ? mode : -1;
}

enum { BOTW_WORD, BOTW_ADRP, BOTW_BRANCH, BOTW_CALL };
typedef struct { uint32_t site, value; unsigned kind; } dm_botw_check;
static inline int dm_botw_verify(const char *build, const uint8_t *image,
                                 uint64_t size, uint64_t text,
                                 int64_t patch, uint64_t state) {
    static const dm_botw_check v190[] = {
        {0x112670c, 0x1e204160, BOTW_WORD},
        {0x1126710, 0x71000b7f, BOTW_WORD},
        {0x112665c, 0x52800078, BOTW_WORD},
        {0x1126748, 0x71000d1f, BOTW_WORD},
        {0x1126794, 0x71000d3f, BOTW_WORD},
        {0x112691c, 0xb40000c0, BOTW_WORD},
        {0x1126974, 0xb40000c0, BOTW_WORD},
        {0xe93dc8, 0x52800021, BOTW_WORD},
        {0x12670a4, 8, BOTW_ADRP},
        {0x12670a8, 0x1e210803, BOTW_WORD},
        {0x12670ac, 0xbd400901, BOTW_WORD},
        {0x151d448, 0x151d454, BOTW_BRANCH},
        {0x151d46c, 9, BOTW_ADRP},
        {0x151d470, 0xbd400121, BOTW_WORD},
        {0x1280ed8, 7, BOTW_ADRP},
        {0x1280ee4, 0xbd4000e0, BOTW_WORD},
        {0xd13910, 0, BOTW_CALL},
        {0xd140d0, 0, BOTW_CALL},
    };
    static const dm_botw_check v160[] = {
        {0xe557e8, 0x52800069, BOTW_WORD},
        {0x150ab50, 8, BOTW_ADRP},
        {0x150ab54, 0xbd400901, BOTW_WORD},
        {0x1c011d0, 0x1c011dc, BOTW_BRANCH},
        {0x1c011e8, 9, BOTW_ADRP},
        {0x1c011f4, 0xbd400121, BOTW_WORD},
        {0x18522fc, 10, BOTW_ADRP},
        {0x1852300, 0xbd400140, BOTW_WORD},
        {0x1821574, 10, BOTW_ADRP},
        {0x1821588, 0xbd400140, BOTW_WORD},
        {0x1618480, 0x1e2e1009, BOTW_WORD},
        {0xfaf62c, 0, BOTW_CALL},
        {0xfafe5c, 0, BOTW_CALL},
    };
    if (!build || !image || size > SIZE_MAX || size > INT64_MAX-(1ll<<27) ||
        patch <= 0 || (uint64_t)patch >= size || !state || (state & 0x3fffu) ||
        text > state || state > (uint64_t)patch || (uint64_t)patch-state < 0x4000) return 0;
    int mode = !strcmp(build, DM_BOTW_V190) ? 190 : !strcmp(build, DM_BOTW_V160) ? 160 : 0;
    if (!mode) return 0;
    if (mode==190 && (DM_BOTW_INVERSE < ((text+0x3fffu)&~0x3fffull) ||
                     state < DM_BOTW_INVERSE+4u)) return 0;
    dm_zelda_image i = {image, size, text, (uint64_t)patch, state+DM_BOTW_AUX};
    const dm_botw_check *rows = mode==190 ? v190 : v160;
    unsigned n = mode==190 ? sizeof v190/sizeof *v190 : sizeof v160/sizeof *v160;
    uint64_t helper=0, tail=mode==190 ? 0xd0b208u : 0x21282a0u;
    if (tail+4>text) return 0;
    for (unsigned k=0; k<n; ++k) {
        dm_botw_check r=rows[k];
        if ((uint64_t)r.site+4>text) return 0;
        if (r.kind==BOTW_WORD && !dm_zelda_word(&i,r.site,r.value)) return 0;
        if (r.kind==BOTW_ADRP && !dm_zelda_adrp(&i,r.site,r.value)) return 0;
        if (r.kind==BOTW_BRANCH && !dm_zelda_jump(&i,r.site,r.value)) return 0;
        if (r.kind==BOTW_CALL) {
            uint64_t dest;
            if (!dm_zelda_entry(&i,r.site,0x94000000u,&dest) || (helper && helper!=dest)) return 0;
            helper=dest;
        }
    }
    if (!helper || !dm_zelda_adrp(&i,helper,7) ||
        !dm_zelda_word(&i,helper+4,mode==190 ? 0x390040e1u : 0x390040e0u) ||
        !dm_zelda_jump(&i,helper+8,tail)) return 0;
    return mode;
}

typedef struct { uint64_t last; } dm_botw_clock;
typedef struct { float ratio, budget, inverse; } dm_botw_sample;
static inline int dm_botw_effective_rate(int requested, int movie) {
    if (movie) return movie==60 ? 60 : 30;
    return requested==-1 || requested==30 || requested==40 || requested==60 ? requested : 30;
}
static inline dm_botw_sample dm_botw_clock_step(dm_botw_clock *c, uint64_t now,
                                               int requested, int movie, int mode) {
    int cap=dm_botw_effective_rate(requested,movie);
    double elapsed=1.0/(cap>0 ? cap : 60);
    if (c->last && now>c->last && now-c->last<=250000000ull)
        elapsed=(now-c->last)/1e9;
    c->last=now;
    double minimum=cap>0 ? 1.0/cap : .001;
    if (elapsed<minimum) elapsed=minimum;
    if (elapsed>2.0/30) elapsed=2.0/30;
    // Unlocked pacing has no host cap. Bound only the DRS/scrolling target
    // to the donor's tested 15..120 range; measured simulation stays separate.
    double rate=cap>0 ? cap : 1.0/elapsed;
    if (rate<15) rate=15;
    if (rate>120) rate=120;
    return (dm_botw_sample){(float)(30*elapsed),
        (float)(rate/30*(mode==190 ? 100.0 : .001)), (float)(30/rate)};
}
#endif
