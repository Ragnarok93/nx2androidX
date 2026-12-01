#ifndef DM_SPARKING_FPS_POLICY_H
#define DM_SPARKING_FPS_POLICY_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
// Peanuts Native PR #302: variable elapsed engine time + 60 Hz battle steps.
// Only this exact rewritten main is eligible. Never write executable pages.
#define DM_SPARKING_FPS_BUILD "764daf48e0d3500e369c1baffa5159d6"
static const struct { uint32_t off, word; } dm_sparking_fps_words[] = {
    {0x4094f30,0xd503201f}, {0x4094fb0,0xd503201f},
    {0x4095190,0x14000007}, {0x4095248,0x1400000a},
    {0x4095278,0xd503201f}, {0x17dbc80,0xd503201f},
    {0x17dcaf0,0xd503201f}, {0x17ea0b0,0xd503201f},
    {0x1817390,0xd503201f}, {0x196bf38,0xd503201f},
    {0x3b34398,0x6b1f03ff},
};
static inline int dm_sparking_fps_verify(const char *build, const uint8_t *text,
                                         size_t size, size_t text_end) {
    if (!build || strcmp(build,DM_SPARKING_FPS_BUILD) || !text || text_end > size) return 0;
    for (size_t i=0; i<sizeof dm_sparking_fps_words/sizeof dm_sparking_fps_words[0]; ++i) {
        size_t off=dm_sparking_fps_words[i].off;
        if (off > text_end || text_end-off < 4) return 0;
        uint32_t word;
        memcpy(&word,text+off,4);
        if (word != dm_sparking_fps_words[i].word) return 0;
    }
    return 1;
}
#endif
