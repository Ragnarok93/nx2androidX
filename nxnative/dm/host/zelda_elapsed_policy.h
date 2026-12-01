#ifndef DM_ZELDA_ELAPSED_POLICY_H
#define DM_ZELDA_ELAPSED_POLICY_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// TotK 1.4.3's existing FRAME_STEP stubs already include a measured-time
// path selected by state+0x20 == 0. Validate the entire timing contract before
// enabling it, including float readers, movie hooks and presentation cuts.
// No metadata or rewriter version alone proves the executable is compatible.
#define DM_ZELDA_ELAPSED_BUILD "277178b7dba1b6d4949a84778d4abc58"
typedef struct {
    const uint8_t *image;
    uint64_t size, text, patch, state;
} dm_zelda_image;
static inline int dm_zelda_words(const dm_zelda_image *i, uint64_t off,
                                  const uint32_t *words, size_t n) {
    return off <= i->size && n <= (i->size - off) / 4 &&
           !(off & 3) && !memcmp(i->image + off, words, n * 4);
}
static inline int dm_zelda_word(const dm_zelda_image *i, uint64_t off, uint32_t word) {
    return dm_zelda_words(i, off, &word, 1);
}
static inline int dm_zelda_branch(const dm_zelda_image *i, uint64_t site,
                                   uint32_t opcode, uint64_t *target) {
    uint32_t w;
    if ((site & 3) || site > i->size || i->size - site < 4) return 0;
    memcpy(&w, i->image + site, 4);
    if ((w & 0xfc000000u) != opcode) return 0;
    int64_t delta = w & 0x03ffffffu;
    if (delta & (1ll << 25)) delta -= 1ll << 26;
    int64_t dest = (int64_t)site + delta * 4;
    if (dest < 0 || (uint64_t)dest >= i->size) return 0;
    *target = (uint64_t)dest;
    return 1;
}
static inline int dm_zelda_entry(const dm_zelda_image *i, uint64_t site,
                                  uint32_t opcode, uint64_t *target) {
    return site < i->text && dm_zelda_branch(i, site, opcode, target) && *target >= i->patch;
}
static inline int dm_zelda_jump(const dm_zelda_image *i, uint64_t at, uint64_t dest) {
    uint64_t actual;
    return dm_zelda_branch(i, at, 0x14000000u, &actual) && actual == dest;
}
static inline int dm_zelda_adrp(const dm_zelda_image *i, uint64_t at, unsigned reg) {
    int64_t imm = (int64_t)(i->state >> 12) - (int64_t)(at >> 12);
    if (imm < -(1ll << 20) || imm >= (1ll << 20)) return 0;
    uint32_t bits = (uint32_t)imm & 0x1fffffu;
    return dm_zelda_word(i, at, 0x90000000u | ((bits & 3) << 29) | ((bits >> 2) << 5) | reg);
}
static inline int dm_zelda_elapsed_verify(const char *build, const uint8_t *image,
                                          uint64_t size, uint64_t text,
                                          int64_t patch, uint64_t state) {
    if (!build || strcmp(build, DM_ZELDA_ELAPSED_BUILD) || !image ||
        size > SIZE_MAX || size > INT64_MAX - (1ll << 27) || patch <= 0 ||
        (uint64_t)patch >= size || !state || (state & 0xfffu) || text > state ||
        state > (uint64_t)patch || (uint64_t)patch - state < 0x40) return 0;
    dm_zelda_image i = {image, size, text, (uint64_t)patch, state};
    uint64_t p;
    static const uint32_t whole[] = {
        0xbd400200,0x1e202008,0x54000640,0xb9402202,0x340001a2,0x1e230041,
        0x1e27d003,0x1e211872,0x1e322a52,0xbd002412,0x52800785,0x1ac208a5,
        0xb9005005,0xf9401a04,0x8b224084,0xf9001a04
    };
    static const uint32_t elapsed[] = {
        0xf9406c22,0x9e630041,0x529f0003,0x72a02483,0x1e630062,0x1e621821,
        0xb9400604,0x1e27d003,0x7100009f,0x1e201c60,0x1e22c000,0x1e6e1003,
        0x1e601864,0x1e65d005,0x1e651865,0xfd400606,0x1e663827,0x1e6448e7,
        0x1e6558e7,0x1e6728c6,0x1e6138c6,0x2f00e410,0x1e7048c6,0x1e6a1011,
        0x1e7158c6,0xfd000606,0x1e671872,0x1e624252,0xbd002412,0x1e380245,
        0xb9005005,0xfd400e13,0x1e672a73,0xfd000e13
    };
    if (!dm_zelda_entry(&i, 0x2db18c, 0x14000000u, &p) || !dm_zelda_adrp(&i, p, 16) ||
        !dm_zelda_words(&i,p+4,whole,2) ||
        !dm_zelda_words(&i,p+16,whole+3,sizeof whole/4-3)) return 0;
    int variant=dm_zelda_word(&i,p+12,0x540006a0u)?2:dm_zelda_word(&i,p+12,whole[2])?1:0;
    if(!variant) return 0;
    p += 4 + sizeof whole;
    if (!dm_zelda_jump(&i,p,0x2db284) || !dm_zelda_words(&i,p+4,elapsed,8)) return 0;
    p += 4+8*4;
    if(variant==2) {
        static const uint32_t movie_rate[]={0xb9401603,0x34000043,0x1e270063};
        if(!dm_zelda_words(&i,p,movie_rate,3)) return 0;
        p+=sizeof movie_rate;
    }
    if(!dm_zelda_words(&i,p,elapsed+8,sizeof elapsed/4-8)) return 0;
    p+=sizeof elapsed-8*4;
    if (!dm_zelda_jump(&i, p, 0x2db284) || !dm_zelda_word(&i, p+4, 0x39416009) ||
        !dm_zelda_jump(&i, p+8, 0x2db190)) return 0;
    static const struct { uint32_t site, cvt, reg; } readers[] = {
        {0x2daa54,0x2daa6c,19},{0x3e562c,0x3e5638,22}
    };
    for (unsigned k=0; k<sizeof readers/sizeof readers[0]; ++k) {
        uint32_t r = readers[k].reg;
        const uint32_t words[] = {0xb9400211,0x34000071,0xbd422400u | r<<5,
                                 0x14000003,0xbd425000u | r<<5,0x5e21d800,0xa8c147f0};
        if (!dm_zelda_entry(&i, readers[k].site, 0x14000000u, &p) ||
            !dm_zelda_word(&i, readers[k].cvt, 0xd503201f) || !dm_zelda_word(&i, p, 0xa9bf47f0) ||
            !dm_zelda_adrp(&i, p+4, 16) || !dm_zelda_words(&i, p+8, words, sizeof words/4) ||
            !dm_zelda_jump(&i, p+8+sizeof words, readers[k].site+4)) return 0;
    }
    static const uint32_t fade[] = {0xb9400108,0x340001a8,0x1e202028,0x54000101,
        0x785fa308,0x7100151f,0x540000a1,0x785f8308,0x7100151f,0x54000041,
        0x1e2e1008,0x1f08040a,0x1e202008,0x14000003,0x1e202008,0x1f08040a};
    static const uint32_t swap[] = {0xb9400210,0x34000070,0x52800021,0x14000002,0x3940a261};
    return (dm_zelda_entry(&i, 0x1fbc80, 0x14000000u, &p) && dm_zelda_word(&i, 0x1fbc84, 0xd503201f) &&
        dm_zelda_adrp(&i,p,8) && dm_zelda_words(&i,p+4,fade,sizeof fade/4) && dm_zelda_jump(&i,p+4+sizeof fade,0x1fbc88) &&
        dm_zelda_entry(&i,0xbe14a8,0x14000000u,&p) && dm_zelda_adrp(&i,p,16) &&
        dm_zelda_words(&i,p+4,swap,sizeof swap/4) && dm_zelda_jump(&i,p+4+sizeof swap,0xbe14ac) &&
        dm_zelda_entry(&i,0x2b36100,0x94000000u,&p) && dm_zelda_adrp(&i,p,16) &&
        dm_zelda_word(&i,p+4,0x52800031) && dm_zelda_word(&i,p+8,0xb9000611) && dm_zelda_jump(&i,p+12,0x772fd8) &&
        dm_zelda_entry(&i,0x2b33918,0x14000000u,&p) && dm_zelda_adrp(&i,p,16) &&
        dm_zelda_word(&i,p+4,0xb900061f) && dm_zelda_jump(&i,p+8,0x2bb9890)) ? variant : 0;
}

// Uncapped host pacing uses the guest timer's own single-tick minimum step,
// not target 0 (which restores the original 30 FPS engine path). The finite
// reciprocal prevents division by zero/overflow for a zero measured interval.
static inline float dm_zelda_elapsed_cap(int requested) {
    return requested == -1 ? 19200000.0f :
           requested == 30 || requested == 40 || requested == 60 ? (float)requested : 0.0f;
}
static inline int dm_zelda_elapsed_effective(int requested, int movie) {
    return movie && requested ? (movie==60 ? 60 : 30) : requested;
}
#endif
