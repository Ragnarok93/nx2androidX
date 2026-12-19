// Android port, Vulkan backend: the game's shaders (see gfx_vk.h).
// The bundle (written by dm/android/tools/shader_vk.py; its format in dm/android/tools/dmsv.py) is mapped read-only: entries sorted by key, each the SPIR-V of one Switch
// shader and its binary reflection. Version 2 stores each SPIR-V module as one zstd frame (dm/third_party/zstd), decompressed when the shader is first made (bundle_spv).
// The translator numbers every stage's bindings from 0 in set 0; at module creation each stage's bindings move to a set of its own (vertex 0, fragment 1,
// geometry 2, tessellation 3 / 4; compute 0) by rewriting the DescriptorSet decorations, so a program's stages never collide.
#include "gfx_vk.h"
#include "gfx_vk_spv_fout.h"
#include "gfx_vk_spv_position.h"
#include "gfx_vk_world_precision.h"
#include "gfx_vk_cbuf_extent.h"
#include "gfx_vk_spv_texel.h"
#include "gfx_vk_guest_filter.h"
#include "gfx_vk_resolution_support.h"
#include "nvn_hmap.h"
#include "zstd.h"
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int guest_filter_certified(uint32_t stage, const uint32_t *spirv, uint32_t words) {
    // Certificate for the audited smoothstep-only fragment program. It
    // covers the executable and descriptor interface independently of its
    // NVN key, and is checked before Vulkan driver-specific rewrites.
    static const uint8_t smoothstep_digest[CC_SHA256_DIGEST_LENGTH] = {
        0x0d, 0xef, 0x8f, 0x7a, 0x7a, 0x9a, 0x83, 0xb1, 0x2a, 0xce, 0x3e, 0xa2, 0x96, 0xb4, 0x8b, 0xeb,
        0xfb, 0xba, 0x71, 0xac, 0x3f, 0xa1, 0xb7, 0xa9, 0xf8, 0x32, 0x13, 0xe2, 0x8d, 0xdd, 0x3c, 0xcd,
    };
    if (stage != 1 || words != 797) return 0;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(spirv, words * sizeof *spirv, digest);
    return memcmp(digest, smoothstep_digest, sizeof digest) == 0;
}

// spv_size: 0 = the SPIR-V is stored as it is (spv_len bytes; every version 1 entry), else a zstd frame of spv_len bytes that decompresses to spv_size (version 2)
typedef struct __attribute__((packed)) { uint64_t key; uint32_t stage, spv_off, spv_len, refl_off, refl_len, spv_size; } bent;
static const uint8_t *g_bundle; static uint32_t g_nent; static const bent *g_ent;
// Validate only the index before publishing pointers into the mapping. Payloads
// and reflection headers stay untouched until their shader is requested.
void vk_shaders_open(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC); struct stat st;
    if (fd < 0 || fstat(fd, &st)) { if (getenv("DM_GL_ACTIVE")) VKLOG("no shader bundle at %s: an OpenGL ES game (gl_android.c) needs none", path);
                                    else VKLOG("[RED] no shader bundle at %s: nothing will be drawn", path); if (fd >= 0) close(fd); return; }
    const uint8_t *b = st.st_size >= 12 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED; close(fd);
    if (b == MAP_FAILED || memcmp(b, "DMSV", 4)) { VKLOG("[RED] %s is not a shader bundle", path); if (b != MAP_FAILED) munmap((void *)b, (size_t)st.st_size); return; }
    uint32_t ver, n, nz = 0, bad = 0; memcpy(&ver, b + 4, 4); memcpy(&n, b + 8, 4); const bent *t = (const bent *)(b + 12); uint64_t sz = (uint64_t)st.st_size, raw = 0, stored = 0;
    if (ver < 1 || ver > 2) { VKLOG("[RED] %s: shader bundle version %u, this host reads 1 and 2: nothing will be drawn", path, ver); munmap((void *)b, (size_t)sz); return; }
    uint64_t table_end = 12 + 32ull * n;
    if (table_end > sz) bad = 1;
    else for (uint32_t i = 0; i < n; i++) { const bent *e = &t[i];
        if (e->stage > 5 || (i && e->key <= t[i - 1].key) || (ver == 1 && e->spv_size) ||
            e->spv_off < table_end || (uint64_t)e->spv_off + e->spv_len > sz ||
            e->refl_off < table_end || (uint64_t)e->refl_off + e->refl_len > sz || e->refl_len < 20) { bad++; continue; }
        raw += e->spv_size ? e->spv_size : e->spv_len; stored += e->spv_len; nz += e->spv_size != 0; }
    if (bad) { VKLOG("[RED] %s: invalid shader index (%u bad records, %u shaders, %llu bytes): nothing will be drawn", path, bad, n, (unsigned long long)sz); munmap((void *)b, (size_t)sz); return; }
    g_bundle = b; g_nent = n; g_ent = t;
    VKLOG("shader bundle %s: version %u, %u shaders (%u zstd-compressed), %.1f MB; SPIR-V %.1f MB stored, %.1f MB decompressed; shader_compatibility_version=dmsv-%u", path, ver, n, nz, sz / 1048576.0, stored / 1048576.0, raw / 1048576.0, ver);
}
static void bundle_open_once(void) {
    const char *p = getenv("DM_VK_SHADERS"); char buf[1024];
    if (!p) { const char *r = getenv("DM_ROOT"); snprintf(buf, sizeof buf, "%s/shaders.dmsv", r ? r : "."); p = buf; }
    vk_shaders_open(p);
}
// once, and every caller waits until it is open: the replay and the prewarm threads both look shaders up at start, and a lookup that ran before the bundle
// was open cached its shader as missing for good (every draw skipped as "no program" in some runs)
static void bundle_auto(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, bundle_open_once); }
int vk_shader_keys(uint32_t stage, uint64_t *out, int max) {   // the bundle's shaders of one stage (gfx_vk_exec.c compute_warm)
    bundle_auto(); int n = 0;
    for (uint32_t i = 0; i < g_nent && n < max; i++) { uint32_t st; memcpy(&st, &g_ent[i].stage, 4); if (st == stage) memcpy(&out[n++], &g_ent[i].key, 8); }
    return n;
}
static const bent *find(uint64_t key) {
    uint32_t lo = 0, hi = g_nent;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; uint64_t k; memcpy(&k, &g_ent[m].key, 8); if (k < key) lo = m + 1; else hi = m; }
    if (lo < g_nent) { uint64_t k; memcpy(&k, &g_ent[lo].key, 8); if (k == key) return &g_ent[lo]; }
    return NULL;
}
int vk_shader_stage(uint64_t key) { bundle_auto(); const bent *e = g_bundle ? find(key) : NULL; return e ? (int)e->stage : -1; }   // the NVN stage the bundle has this shader as
// A shader's SPIR-V as the host's own copy (patched at module creation, then kept for the variants: vkshader_t spv), copied out of the mapping or decompressed from its zstd
// frame. Called outside g_sh_mu: the replay thread looks its shaders up under that lock while the prewarm threads make theirs. Decompression contexts (94 KB each) are kept
// for the next shader, one per thread decompressing at once. NULL, logged, when the module is not SPIR-V of its entry's length
static ZSTD_DCtx *g_dctx[8]; static int g_ndctx; static pthread_mutex_t g_dctx_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_unz_n, g_unz_bytes, g_unz_ns;   // modules decompressed, their bytes, the time it took (the log line at 64, 128, 256 ...)
static uint32_t *bundle_spv(const bent *e, uint32_t *nw) {
    uint32_t n = e->spv_size ? e->spv_size : e->spv_len, *w = n >= 20 && !(n & 3) ? malloc(n) : NULL; size_t r = n; char why[96] = "";
    if (w && !e->spv_size) memcpy(w, g_bundle + e->spv_off, n);
    else if (w) {
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        ZSTD_DCtx *dc = NULL; pthread_mutex_lock(&g_dctx_mu); if (g_ndctx) dc = g_dctx[--g_ndctx]; pthread_mutex_unlock(&g_dctx_mu);
        if (!dc) dc = ZSTD_createDCtx();
        r = dc ? ZSTD_decompressDCtx(dc, w, n, g_bundle + e->spv_off, e->spv_len) : 0;   // checks the frame's checksum too
        pthread_mutex_lock(&g_dctx_mu); if (dc && g_ndctx < 8) { g_dctx[g_ndctx++] = dc; dc = NULL; } pthread_mutex_unlock(&g_dctx_mu); ZSTD_freeDCtx(dc);
        clock_gettime(CLOCK_MONOTONIC, &b);
        uint64_t k = __atomic_add_fetch(&g_unz_n, 1, __ATOMIC_RELAXED), by = __atomic_add_fetch(&g_unz_bytes, n, __ATOMIC_RELAXED),
                 ns = __atomic_add_fetch(&g_unz_ns, (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)), __ATOMIC_RELAXED);
        if (k >= 64 && !(k & (k - 1))) VKLOG("shaders: %llu decompressed so far, %.1f MB of SPIR-V in %.1f ms", (unsigned long long)k, by / 1048576.0, ns / 1e6);
    }
    if (!w) snprintf(why, sizeof why, "%u bytes of SPIR-V in its entry, not a module", n);
    else if (ZSTD_isError(r)) snprintf(why, sizeof why, "its SPIR-V does not decompress (zstd error %d, zstd_errors.h)", (int)ZSTD_getErrorCode(r));
    else if (r != n) snprintf(why, sizeof why, "its SPIR-V decompresses to %zu bytes, its entry says %u", r, n);
    else if (w[0] != 0x07230203) snprintf(why, sizeof why, "not SPIR-V (first word %#x)", w[0]);
    else if (w[4]) snprintf(why, sizeof why, "invalid SPIR-V schema %u", w[4]);
    else if (w[1] < 0x10000 || w[1] > 0x10300 || (w[1] & 0xff)) snprintf(why, sizeof why, "unsupported SPIR-V version %#x", w[1]);
    // Our translator emits SPIR-V 1.3 for Vulkan 1.1; check framing before any
    // runtime patcher walks instructions. This is not semantic spirv-val.
    if (!*why) for (uint32_t at = 5; at < n / 4;) {
        uint32_t count = w[at] >> 16;
        if (!count || count > n / 4 - at) { snprintf(why, sizeof why, "invalid SPIR-V instruction at word %u", at); break; }
        at += count;
    }
    if (*why) { VKLOG("[RED] shader %016llx: %s: left out as if missing", (unsigned long long)e->key, why); free(w); return NULL; }
    *nw = n / 4; return w;
}

// Run-time capture: a shader a draw needs that the bundle does not have is saved as DM_ROOT/captured_shaders/<key>.bin ("DMSC", u32 control length, u32 code length, the control
// section as its key hashed it, the code area), and the porter translates the folder into the bundle at the next port (porter/pipeline.py, shader_vk.py --capture).
// Xenoblade Chronicles 3 sets hundreds of programs whose code is in no game file (GLSLC outputs of its Firehawk effects, and vertex / pixel shaders of models: a machine near
// the camera in Everlight Plain drew as a black silhouette, its depth pre-pass drawn and its G-buffer draw skipped); 51 of them in the opening and the first field.
// The game may free a control section once SetShaders returns, so SetShaders keeps a copy of each one the bundle lacks (shader_set); the file is written only when a draw misses
// the key (vk_shader_missing) and the code area then still hashes to it
typedef struct { uint64_t key, data; uint32_t nctl, ncode; uint8_t *ctl; } pend_t;
enum { NPEND = 4096 };
static pend_t g_pend[NPEND]; static unsigned g_npend; static pthread_mutex_t g_pend_mu = PTHREAD_MUTEX_INITIALIZER;
static void shader_set(const uint8_t k[8], const void *control, uint64_t data, uint32_t ncode) {
    uint64_t key = 0; for (int i = 0; i < 8; i++) key = key << 8 | k[i];
    if (!key || !control || !data || !ncode || ncode >= (1u << 24) || vk_shader_stage(key) >= 0) return;
    uint32_t nctl = 0x880, own; memcpy(&own, (const uint8_t *)control + 0x20, 4); if (own >= 0x760 && own < 0x880) nctl = own;   // as hle_nvn.c keys_hash
    uint8_t *c = malloc(nctl); if (!c) return; memcpy(c, control, nctl);
    pthread_mutex_lock(&g_pend_mu);
    pend_t *p = &g_pend[g_npend++ % NPEND]; free(p->ctl); *p = (pend_t){key, data, nctl, ncode, c};   // the oldest goes: a draw needs a program soon after it is set
    pthread_mutex_unlock(&g_pend_mu);
}
__attribute__((constructor)) static void shader_set_on(void) { extern void (*g_nvn_on_shader)(const uint8_t *, const void *, uint64_t, uint32_t); g_nvn_on_shader = shader_set; }
void vk_shader_missing(uint64_t key) {
    pend_t p = {0};
    pthread_mutex_lock(&g_pend_mu);
    for (unsigned i = 0; i < NPEND && i < g_npend; i++) if (g_pend[i].key == key && g_pend[i].ctl) { p = g_pend[i]; p.ctl = malloc(p.nctl); if (p.ctl) memcpy(p.ctl, g_pend[i].ctl, p.nctl); break; }
    pthread_mutex_unlock(&g_pend_mu);
    if (!p.ctl) { VKLOG("[RED] shader %016llx is not in the bundle (and was not set while the capture could see it)", (unsigned long long)key); return; }
    uint8_t md[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_CTX hc; CC_SHA256_Init(&hc); CC_SHA256_Update(&hc, p.ctl, p.nctl); CC_SHA256_Update(&hc, (const void *)(uintptr_t)p.data, p.ncode); CC_SHA256_Final(md, &hc);
    uint64_t now = 0; for (int i = 0; i < 8; i++) now = now << 8 | md[i];
    if (now != key) { VKLOG("[RED] shader %016llx is not in the bundle; its code area changed since SetShaders, not saved", (unsigned long long)key); free(p.ctl); return; }
    const char *r = getenv("DM_ROOT"); char dir[1024], path[1100], tmp[1110]; snprintf(dir, sizeof dir, "%s/captured_shaders", r ? r : "."); mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/%016llx.bin", dir, (unsigned long long)key); snprintf(tmp, sizeof tmp, "%s.part", path);
    struct stat st; if (!stat(path, &st)) { VKLOG("[RED] shader %016llx is not in the bundle: captured in %s by an earlier run, the next port translates it", (unsigned long long)key, path); free(p.ctl); return; }
    FILE *f = fopen(tmp, "wb"); uint32_t hdr[3] = {0x43534d44, p.nctl, p.ncode};   // "DMSC"
    int ok = f && fwrite(hdr, 1, 12, f) == 12 && fwrite(p.ctl, 1, p.nctl, f) == p.nctl && fwrite((const void *)(uintptr_t)p.data, 1, p.ncode, f) == p.ncode;
    if (f && fclose(f)) ok = 0;
    if (!ok || rename(tmp, path)) { VKLOG("[RED] shader %016llx is not in the bundle, and %s could not be written", (unsigned long long)key, path); unlink(tmp); }
    else VKLOG("[RED] shader %016llx is not in the bundle: saved to %s, the next port translates it", (unsigned long long)key, path);
    free(p.ctl);
}
static VkShaderStageFlags stage_flag(int st) {
    switch (st) { case 0: return VK_SHADER_STAGE_VERTEX_BIT; case 1: return VK_SHADER_STAGE_FRAGMENT_BIT; case 2: return VK_SHADER_STAGE_GEOMETRY_BIT;
                  case 3: return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT; case 4: return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT; default: return VK_SHADER_STAGE_COMPUTE_BIT; }
}
static int set_of(int st) { return st == 5 ? 0 : st == 0 ? 0 : st == 1 ? 1 : st == 2 ? 2 : st; }
static VkDescriptorType desc_type(int d) {
    switch (d) { case RD_UBO: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; case RD_SSBO: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; case RD_SAMPLED: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                 case RD_STORAGE: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; case RD_TBUF: return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; case RD_STORAGE_TBUF: return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
                 case RD_IMAGE: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; default: return VK_DESCRIPTOR_TYPE_SAMPLER; }
}
// Stage interfaces. Vulkan requires every input location of a stage to be declared as an output of the stage before it (VUID-RuntimeSpirv-OpEntryPoint-08743);
// the translator writes each stage apart, so a stage may read locations the one before never declares. Xenoblade Chronicles 3's passthrough geometry shaders
// (written out as ordinary ones, forwarding all 16 attributes) follow vertex shaders with two outputs, and Adreno refused those pipelines (VK_ERROR_UNKNOWN).
// The earlier stage then gets a variant that declares the missing vec4 outputs and leaves them unwritten; a vertex shader's variant then stores (0, 0, 0, 1) to them
// as to its own outputs (spv_vs_init), the values Maxwell gives unwritten outputs, where Vulkan leaves them undefined.
static int spv_is_vec4(const uint32_t *w, uint32_t fn, uint32_t t) {   // a vec4 of 32-bit floats, or an array of them (per-vertex inputs)
    for (int depth = 0; depth < 3; depth++) { uint32_t i = 5, found = 0;
        while (i < fn) { uint32_t n = w[i] >> 16; if (!n) return 0; if (w[i + 1] == t && ((w[i] & 0xffff) == 23 || (w[i] & 0xffff) == 28 || (w[i] & 0xffff) == 32)) { found = i; break; } i += n; }
        if (!found) return 0; uint32_t op = w[found] & 0xffff;
        if (op == 32) { t = w[found + 3]; continue; }   // OpTypePointer
        if (op == 28) { t = w[found + 2]; continue; }   // OpTypeArray
        if (w[found + 3] != 4) return 0; for (i = 5; i < fn;) { if ((w[i] & 0xffff) == 22 && w[i + 1] == w[found + 2]) return w[i + 2] == 32; i += w[i] >> 16; } return 0; }
    return 0;
}
static void spv_io_locs(const uint32_t *w, uint32_t nw, uint32_t *in, uint32_t *out) {
    *in = *out = 0; uint32_t fn = nw;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16; if (!n) return; if ((w[i] & 0xffff) == 54) { fn = i; break; } i += n; }
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16;
        if ((w[i] & 0xffff) == 71 && n == 4 && w[i + 2] == 30 && w[i + 3] < 32) {   // OpDecorate Location
            uint32_t v = w[i + 1];
            for (uint32_t j = 5; j < fn;) { uint32_t m = w[j] >> 16; if ((w[j] & 0xffff) == 59 && w[j + 2] == v) {
                    if (spv_is_vec4(w, fn, w[j + 1])) { if (w[j + 3] == 1) *in |= 1u << w[i + 3]; else if (w[j + 3] == 3) *out |= 1u << w[i + 3]; }
                    else if (w[j + 3] == 3) *out |= 1u << w[i + 3];   // an output of another type still takes its location
                    break; }
                j += m; } }
        i += n; }
}
// A vertex shader's outputs start as (0, 0, 0, 1), as on Maxwell: the translator stores only the components the shader writes and Vulkan leaves the rest
// undefined (dmsh_build.py vs_init does the same for the Apple chain, found on Link's Awakening's lighting). Pokémon Legends: Arceus's deferred lighting draws
// with vertex shader 1327af7c2b78070e, which writes out0.xy only, and its pixel shaders divide by in0.w: every lit pixel was wrong (a washed-out picture,
// dark hair and cloth turned white). Each vec4 output with a Location gets that value stored at the entry point's start. NULL when the module is not as expected
static uint32_t *spv_vs_init(const uint32_t *w, uint32_t nw, uint32_t *onw) {
    uint32_t bound = w[3], fn = 0, ep = 0, f32 = 0, v4 = 0, c0 = 0, c1 = 0; uint8_t *ptr = calloc(bound, 1), *loc = calloc(bound, 1); uint32_t vars[32], nv = 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) goto fail;
        if (op == 54) { fn = i; break; }
        if (op == 15 && n >= 3 && w[i + 1] == 0) ep = w[i + 2];   // OpEntryPoint Vertex
        if (op == 22 && n == 3 && w[i + 2] == 32) f32 = w[i + 1];
        if (op == 23 && n == 4 && w[i + 2] == f32 && w[i + 3] == 4 && f32) v4 = w[i + 1];
        if (op == 32 && n == 4 && w[i + 2] == 3 && v4 && w[i + 3] == v4 && w[i + 1] < bound) ptr[w[i + 1]] = 1;   // OpTypePointer Output vec4
        if (op == 43 && n == 4 && w[i + 1] == f32 && f32) { if (w[i + 3] == 0) c0 = w[i + 2]; else if (w[i + 3] == 0x3f800000) c1 = w[i + 2]; }
        if (op == 71 && n == 4 && w[i + 2] == 30 && w[i + 1] < bound) loc[w[i + 1]] = 1;   // Location
        i += n; }
    if (!fn || !ep || !v4) goto fail;
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16; if ((w[i] & 0xffff) == 59 && n >= 4 && w[i + 3] == 3 && w[i + 1] < bound && ptr[w[i + 1]] && w[i + 2] < bound && loc[w[i + 2]] && nv < 32) vars[nv++] = w[i + 2]; i += n; }
    if (!nv) goto fail;
    uint32_t at = 0;   // the entry point's first block, after its OpVariables
    for (uint32_t i = fn; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) goto fail;
        if (op == 54 && w[i + 2] == ep) { uint32_t j = i + n; while (j < nw && (w[j] & 0xffff) != 248) j += w[j] >> 16; j += 2;
            while (j < nw && ((w[j] & 0xffff) == 59 || (w[j] & 0xffff) == 8 || (w[j] & 0xffff) == 317)) j += w[j] >> 16; at = j; break; }
        i += n; }
    if (!at || at >= nw) goto fail;
    uint32_t dec[16], nd = 0, id = bound;
    if (!c0) { c0 = id++; dec[nd++] = 4u << 16 | 43; dec[nd++] = f32; dec[nd++] = c0; dec[nd++] = 0; }
    if (!c1) { c1 = id++; dec[nd++] = 4u << 16 | 43; dec[nd++] = f32; dec[nd++] = c1; dec[nd++] = 0x3f800000; }
    uint32_t cv = id++; dec[nd++] = 7u << 16 | 44; dec[nd++] = v4; dec[nd++] = cv; dec[nd++] = c0; dec[nd++] = c0; dec[nd++] = c0; dec[nd++] = c1;   // OpConstantComposite
    uint32_t *o = malloc(((size_t)nw + nd + 3 * nv) * 4), no = 0;
    memcpy(o, w, (size_t)fn * 4); no = fn; o[3] = id;
    memcpy(&o[no], dec, nd * 4); no += nd;
    memcpy(&o[no], &w[fn], (size_t)(at - fn) * 4); no += at - fn;
    for (uint32_t k = 0; k < nv; k++) { o[no++] = 3u << 16 | 62; o[no++] = vars[k]; o[no++] = cv; }   // OpStore
    memcpy(&o[no], &w[at], (size_t)(nw - at) * 4); no += nw - at;
    free(ptr); free(loc); *onw = no; return o;
fail:
    free(ptr); free(loc); return NULL;
}
static uint32_t *spv_add_outputs(const uint32_t *w, uint32_t nw, uint32_t mask, uint32_t *onw) {
    uint32_t fn = nw, ep = 0, lastdec = 0, bound = w[3], f32 = 0, v4 = 0, pv4 = 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) return NULL; if (op == 54) { fn = i; break; }
        if (op == 15 && !ep) ep = i; if (op == 71 || op == 72) lastdec = i + n;
        if (op == 22 && w[i + 2] == 32) f32 = w[i + 1];
        i += n; }
    if (!ep || !lastdec || !f32) return NULL;
    for (uint32_t i = 5; i < fn;) { if ((w[i] & 0xffff) == 23 && w[i + 2] == f32 && w[i + 3] == 4) v4 = w[i + 1]; i += w[i] >> 16; }
    if (v4) for (uint32_t i = 5; i < fn;) { if ((w[i] & 0xffff) == 32 && w[i + 2] == 3 && w[i + 3] == v4) pv4 = w[i + 1]; i += w[i] >> 16; }
    int k = __builtin_popcount(mask); uint32_t ids[32], nid = 0;
    uint32_t *o = malloc(((size_t)nw + 16 * k + 16) * 4), no = 5; memcpy(o, w, 20);
    for (int l = 0; l < 32; l++) if (mask >> l & 1) ids[nid++] = bound++;
    uint32_t tv4 = v4 ? v4 : bound++, tpv4 = pv4 ? pv4 : bound++;
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16;
        if (i == ep) { o[no++] = (n + nid) << 16 | 15; memcpy(&o[no], &w[i + 1], (n - 1) * 4); no += n - 1; memcpy(&o[no], ids, nid * 4); no += nid; }   // the entry point lists them
        else { memcpy(&o[no], &w[i], n * 4); no += n; }
        i += n;
        if (i == lastdec) { uint32_t q = 0; for (int l = 0; l < 32; l++) if (mask >> l & 1) { o[no++] = 4u << 16 | 71; o[no++] = ids[q++]; o[no++] = 30; o[no++] = (uint32_t)l; } }   // Location
    }
    if (!v4) { o[no++] = 4u << 16 | 23; o[no++] = tv4; o[no++] = f32; o[no++] = 4; }
    if (!pv4) { o[no++] = 4u << 16 | 32; o[no++] = tpv4; o[no++] = 3; o[no++] = tv4; }
    for (uint32_t q = 0; q < nid; q++) { o[no++] = 4u << 16 | 59; o[no++] = tpv4; o[no++] = ids[q]; o[no++] = 3; }   // OpVariable Output
    memcpy(&o[no], &w[fn], (nw - fn) * 4); no += nw - fn;
    o[3] = bound; *onw = no; return o;
}
static nvn_hmap g_shaders = {.klen = 16};   // {key, stage} → vkshader_t*
static pthread_mutex_t g_sh_mu = PTHREAD_MUTEX_INITIALIZER;
// Published variants own separate mutable metadata. Keep their expensive
// rewrites and module creation serialized, but not under the base registry lock.
static pthread_mutex_t g_variant_mu = PTHREAD_MUTEX_INITIALIZER;
// Shared layouts keep pipeline layouts and descriptor bindings reusable across shaders; g_sh_mu protects this cache too.
static VkDescriptorSetLayout shader_layout(const VkDescriptorSetLayoutBinding *b, uint32_t n) {
    struct { uint32_t n, b[96][4]; } k = {.n = n};
    static nvn_hmap cache = {.klen = sizeof k};
    for (uint32_t i = 0; i < n; i++) {
        uint32_t j = i;
        while (j && k.b[j - 1][0] > b[i].binding) { memcpy(k.b[j], k.b[j - 1], sizeof k.b[j]); j--; }
        k.b[j][0] = b[i].binding; k.b[j][1] = b[i].descriptorType; k.b[j][2] = b[i].descriptorCount; k.b[j][3] = b[i].stageFlags;
    }
    VkDescriptorSetLayout layout = nvn_hm_get(&cache, &k);
    if (!layout) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, n, b};
        VKCHK(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &layout));
        void vk_dsl_register(VkDescriptorSetLayout l, const VkDescriptorSetLayoutBinding *b, uint32_t n); vk_dsl_register(layout, b, n);
        nvn_hm_put(&cache, &k, layout);
    }
    return layout;
}
// Published shader objects live for the device lifetime. Positive entries
// can bypass the registry mutex; misses (including lookahead) remain live.
static __thread struct { uint64_t key; int stage; vkshader_t *shader; } g_shader_memo[64];
static unsigned shader_memo_slot(uint64_t key,int stage) {
    return (unsigned)((key ^ (key >> 32) ^ ((uint64_t)(unsigned)stage * UINT64_C(0x9e3779b9))) & 63u);
}
static vkshader_t *shader_memo_get(uint64_t key,int stage) {
    unsigned i=shader_memo_slot(key,stage);
    return g_shader_memo[i].key==key && g_shader_memo[i].stage==stage ? g_shader_memo[i].shader : NULL;
}
static vkshader_t *shader_memo_put(uint64_t key,int stage,vkshader_t *s) {
    if (!s || s==(void *)1) return NULL;
    unsigned i=shader_memo_slot(key,stage);
    g_shader_memo[i]=(typeof(g_shader_memo[0])){key,stage,s};
    return s;
}
static vkshader_t *vk_shader_q(uint64_t key, int stage, int quiet);
vkshader_t *vk_shader(uint64_t key, int stage) { return vk_shader_q(key, stage, 0); }
// Lookahead must not compile shaders or populate the module cache.
vkshader_t *vk_shader_cached(uint64_t key,int stage) {
    vkshader_t *memo=shader_memo_get(key,stage);if(memo)return memo;
    struct { uint64_t key,stage; } hk={key,(uint64_t)stage};
    pthread_mutex_lock(&g_sh_mu);
    vkshader_t *s=nvn_hm_get(&g_shaders,&hk);
    pthread_mutex_unlock(&g_sh_mu);
    return shader_memo_put(key,stage,s);
}
// A geometry shader's input primitive is fixed when it is translated, and Maxwell's shader header doesn't give it: shader_vk.py translates each geometry shader for
// triangles under its own key and for the other four kinds under derived keys. Read as triangles, the points Xenoblade Chronicles 3's particle updates draw were taken
// three at a time (Vulkan leaves a mismatch undefined), and the particles' records came out wrong: no husk particles, send-off particles or item orbs
vkshader_t *vk_shader_gs_topo(vkshader_t *gs, VkPrimitiveTopology topo) {
    int t;
    switch (topo) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: t = 0; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: t = 1; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: t = 2; break;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY: t = 4; break;
    default: return gs;   // triangles (lists, strips, fans): the shader's own translation
    }
    if (!gs) return gs;
    vkshader_t *v = vk_shader_q(gs->key ^ ((uint64_t)(t + 1) * 0x9E3779B97F4A7C15ull), 2, 1);
    { static int n; if (n < 8) { n++; VKLOG("geometry shader %016llx drawn with topology %d: %s", (unsigned long long)gs->key, (int)topo, v ? "its translation for that input" : "[RED] no translation for that input in the bundle, the triangles one"); } }
    if (!v) return gs;
    v->xfb = gs->xfb; memcpy(v->xfb_stride, gs->xfb_stride, sizeof v->xfb_stride);
    return v;
}
static vkshader_t *vk_shader_q(uint64_t key, int stage, int quiet) {
    vkshader_t *memo=shader_memo_get(key,stage);if(memo)return memo;
    bundle_auto();
    struct { uint64_t key; uint64_t stage; } hk = {key, (uint64_t)stage};
    pthread_mutex_lock(&g_sh_mu);
    vkshader_t *s = nvn_hm_get(&g_shaders, &hk);
    if (s) { pthread_mutex_unlock(&g_sh_mu); return shader_memo_put(key,stage,s); }
    const bent *e = g_bundle ? find(key) : NULL;
    if (!e) { nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu);
              static int n; if (!quiet && n++ < 16) VKLOG("[RED] shader %016llx (stage %d) is not in the bundle", (unsigned long long)key, stage); return NULL; }
    pthread_mutex_unlock(&g_sh_mu);
    uint32_t nw = 0, *w = bundle_spv(e, &nw);   // copied or decompressed outside the lock
    pthread_mutex_lock(&g_sh_mu);
    if ((s = nvn_hm_get(&g_shaders, &hk))) { pthread_mutex_unlock(&g_sh_mu); free(w); return shader_memo_put(key,stage,s); }   // another thread made it meanwhile
    if (!w) { nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu); return NULL; }
    // A SampleId input requires the enabled Vulkan sampleRateShading feature.
    // Never submit an invalid module or silently return sample 0 on a device
    // that does not expose it. Other shaders retain the existing path.
    if (!V.has_sample_rate) {
        for (uint32_t i = 5; i < nw;) {
            uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
            if (!n || n > nw - i) break;
            if (op == 17 && n == 2 && w[i + 1] == 35) { // OpCapability SampleRateShading
                VKLOG("[RED] shader %016llx requires sampleRateShading, unavailable on this device", (unsigned long long)key);
                free(w); nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu); return NULL;
            }
            i += n;
        }
    }
    // reflection
    const uint8_t *r = g_bundle + e->refl_off; uint32_t hdr[5]; memcpy(hdr, r, 20);
    // Counts must fit this record, not merely the mapped file; widen before multiplying.
    if (20 + 20ull * hdr[0] + hdr[1] > e->refl_len) {
        VKLOG("[RED] shader %016llx: reflection exceeds its record: left out as if missing", (unsigned long long)key);
        free(w); nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu); return NULL;
    }
    s = calloc(1, sizeof *s);
    if (!s) {
        VKLOG("[RED] shader %016llx: metadata allocation failed",(unsigned long long)key);
        free(w); pthread_mutex_unlock(&g_sh_mu); return NULL;
    }
    s->key = key; s->stage = stage; s->set = set_of(stage);
    s->nbind = (int)hdr[0]; s->c1_len = hdr[1]; memcpy(s->local, hdr + 2, 12);
    s->b = (const dmsv_bind *)(r + 20); s->c1 = r + 20 + (size_t)20 * s->nbind;
    s->refl_extra_len = (uint32_t)(e->refl_len - (20 + 20ull * hdr[0] + hdr[1]));
    // Bad or legacy optional metadata disables scaling, never the original
    // shader. The immutable trailer is checked once, not on every draw.
    if (s->refl_extra_len && !nx_rs_ref_valid(s->c1+s->c1_len,s->refl_extra_len))
        s->refl_extra_len=0;
    // Recover legacy sampled texel numeric classes before remapping set 0.
    for(int i=0;i<s->nbind&&i<96;i++)
        if(s->b[i].desc==RD_TBUF && (s->b[i].kind==RK_TBUF||s->b[i].kind==RK_TBUF_UBO))
            s->tbuf_numeric[i]=dm_spv_texel_numeric(w,nw,s->b[i].binding,0);
    // SPIR-V with the stage's set
    s->guest_filter_certified = guest_filter_certified(stage, w, nw);
    const char *filter_trace = stage == 1 ? getenv("DM_VK_LOG_FS") : NULL;
    if (filter_trace && strtoull(filter_trace, NULL, 16) == key) {
        uint8_t digest[CC_SHA256_DIGEST_LENGTH];
        char hex[2 * sizeof digest + 1];
        CC_SHA256(w, nw * sizeof *w, digest);
        for (unsigned i = 0; i < sizeof digest; ++i)
            snprintf(hex + 2 * i, 3, "%02x", (unsigned)digest[i]);
        VKLOG("[upscale] guest fragment %016llx: %u SPIR-V words, SHA-256 %s, certificate %s",
              (unsigned long long)key, nw, hex, s->guest_filter_certified ? "matched" : "rejected");
    }
    int f64_used = 0; uint32_t xb = 4;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) break; if (op == 71 && n >= 4 && w[i + 2] == 34) w[i + 3] = (uint32_t)s->set;   // OpDecorate DescriptorSet
        if (op == 22 && n == 3 && w[i + 2] == 64) f64_used = 1;   // OpTypeFloat 64
        if (op == 16 && n >= 3 && w[i + 2] == 11) s->xfb = 1;     // OpExecutionMode Xfb: a vertex shader that captures transform feedback (shader_vk.py xfb_layout)
        if (op == 16 && n >= 3 && (w[i + 2] == 12 || w[i + 2] == 14 || w[i + 2] == 15)) s->depth_repl = 1;   // OpExecutionMode DepthReplacing / DepthGreater / DepthLess
        // each buffer's stride: the translator decorates an output XfbBuffer b, then XfbStride s (OpDecorate, or OpMemberDecorate for gl_Position's block)
        { uint32_t d = op == 71 && n >= 4 ? w[i + 2] : op == 72 && n >= 5 ? w[i + 3] : 0, v = op == 71 ? w[i + 3] : op == 72 && n >= 5 ? w[i + 4] : 0;
          if (d == 36) xb = v; else if (d == 37 && xb < 4) s->xfb_stride[xb] = v; }
        i += n; }
    // without VK_EXT_transform_feedback the capture declarations would make the module invalid: they are dropped (the capture's draws then write nothing, as before)
    if (s->xfb && !V.has_xfb) { uint32_t o = 5;
        for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) { while (i < nw) w[o++] = w[i++]; break; }
            int drop = (op == 17 && n == 2 && w[i + 1] == 53) || (op == 16 && n >= 3 && w[i + 2] == 11) ||   // OpCapability TransformFeedback, OpExecutionMode Xfb
                       (op == 71 && n >= 3 && (w[i + 2] == 36 || w[i + 2] == 37)) || (op == 72 && n >= 4 && (w[i + 3] == 36 || w[i + 3] == 37));   // XfbBuffer / XfbStride
            if (drop) i += n; else for (uint32_t k = 0; k < n; k++) w[o++] = w[i++]; }
        nw = o; s->xfb = 0; VKRED_ONCE(90, "the device has no transform feedback: shaders that capture it run without"); }
    // the translator declares Float64 in every shader; the device has shaderFloat64 off (Adreno has none), which makes the declaration invalid: when the
    // shader has no 64-bit float type it becomes a second Shader declaration
    if (!f64_used) for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || op != 17) break; if (n == 2 && w[i + 1] == 10) w[i + 1] = 1; i += n; }
    // the translator declares fragment shader interlock in every pixel shader; the device has no VK_EXT_fragment_shader_interlock: when the shader uses no
    // interlock instruction, its OpCapability and OpExtension are dropped
    { int used = 0; for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) break; if (op == 5364 || op == 5365) used = 1; i += n; }   // OpBegin/EndInvocationInterlockEXT
      if (!used) { uint32_t o = 5;
        for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) { while (i < nw) w[o++] = w[i++]; break; }
            int drop = (op == 17 && n == 2 && (w[i + 1] == 5378 || w[i + 1] == 5363 || w[i + 1] == 5372)) ||   // FragmentShader{Pixel,Sample,ShadingRate}InterlockEXT
                       (op == 10 && !memcmp(&w[i + 1], "SPV_EXT_fragment_shader_interlock", 33));
            if (drop) i += n; else for (uint32_t k = 0; k < n; k++) w[o++] = w[i++]; }
        nw = o; } }
    // subgroup operations of a class the stage lacks (not in supportedStages, VUID-RuntimeSpirv-None-06343; a class not in supportedOperations; quad operations outside
    // fragment and compute without quadOperationsInAllStages, -06342): the module runs as subgroups of one invocation (gfx_vk_subgroup.c). On a Retroid Pocket 5
    // (Adreno 650, Turnip: compute alone) Pokemon Pokopia's fragment shader 541aa7b27f1fae4d, the translator's SHFL helper, lost the device at the title screen.
    // Qualcomm's driver on the Y700 (Adreno 830) lists fragment and compute alone too: 12 of Tears of the Kingdom's vertex shaders (ballots) and 1 of Xenoblade
    // Chronicles 3's are rewritten there. DM_VK_SUBGROUP_ONE_LANE=0 (start-up): no module is rewritten, as before, for A/B tests
    static int one_lane = -1; if (one_lane < 0) { const char *e = getenv("DM_VK_SUBGROUP_ONE_LANE"); one_lane = !(e && !atoi(e)); if (!one_lane) VKLOG("subgroups: no one-invocation rewrite (DM_VK_SUBGROUP_ONE_LANE=0)"); }
    if (one_lane) { uint32_t ops = V.sg_stages & stage_flag(stage) ? V.sg_ops : 0; if (stage != 1 && stage != 5 && !V.sg_quad_all) ops &= ~(uint32_t)VK_SUBGROUP_FEATURE_QUAD_BIT;
      char why[64]; uint32_t n2 = 0, *w2 = spv_one_lane(w, nw, ops, &n2, why, sizeof why);
      if (w2) { free(w); w = w2; nw = n2; VKLOG("shader %016llx (stage %d): subgroups of one invocation (the device's subgroup operations in this stage: %#x)", (unsigned long long)key, stage, ops); }
      else if (why[0]) VKLOG("[RED] shader %016llx (stage %d) uses subgroup operations the device lacks in this stage (it has %#x), and %s is not covered by the one-invocation rewrite: left as it is", (unsigned long long)key, stage, ops, why); }
    if (stage == 0) { uint32_t n2 = 0, *w2 = spv_vs_init(w, nw, &n2); if (w2) { free(w); w = w2; nw = n2; } }
    // Maxwell's FMNMX returns the operand that is a number when the other is NaN, and its saturate turns NaN into 0 (IEEE minNum / maxNum, as Metal's fmin / fmax).
    // The translator emits GLSL.std.450 FMin / FMax / FClamp, whose result is undefined for a NaN operand, and Adreno passes the NaN on: their NaN-aware forms NMin /
    // NMax / NClamp give Maxwell's results. Xenoblade Chronicles 3's fur pixel shaders (4fd6e9e891e821cf, f8cc7339c930dc07) take max(0, sqrt(1 - x² - y²)) of
    // their fur direction texels; where x² + y² is just over 1 the NaN went through, the whole fur vector became NaN and its saturate 0, which the motion blur
    // reads as full speed down-left: the Nopons' fur smeared over their faces (the Mac and Eden: clean). DM_VK_NAN_MINMAX=0 (start-up, A/B): as translated
    { static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_NAN_MINMAX"); on = !(e && !strcmp(e, "0")); }
      uint32_t glsl = 0;
      for (uint32_t i = 5; on && i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) break;
          if (op == 11 && n >= 3 && !memcmp(&w[i + 2], "GLSL.std.450", 12)) glsl = w[i + 1];   // OpExtInstImport
          else if (op == 12 && n >= 5 && glsl && w[i + 3] == glsl) { uint32_t *x = &w[i + 4];   // OpExtInst: FMin 37 → NMin 79, FMax 40 → NMax 80, FClamp 43 → NClamp 81
              if (*x == 37) *x = 79; else if (*x == 40) *x = 80; else if (*x == 43) *x = 81; }
          i += n; } }
    uint32_t *original = NULL, original_nw = nw;
    int bindings[]={vk_world_shader(stage,key),vk_world_cascade(stage,key)};
    unsigned rewritten=0;
    if (bindings[0] || bindings[1]) {
        VkFormatProperties r16,rg8;
        vkGetPhysicalDeviceFormatProperties(V.pd,VK_FORMAT_R16_UNORM,&r16);
        vkGetPhysicalDeviceFormatProperties(V.pd,VK_FORMAT_R8G8_UNORM,&rg8);
        const VkFormatFeatureFlags linear=VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        const char *option=getenv("DM_VK_WORLD_R16");
        if (!(r16.optimalTilingFeatures&linear) && (rg8.optimalTilingFeatures&linear) &&
            (!option || atoi(option))) {
            for (int j=0;j<2;j++) {
                int binding=bindings[j];
                if (!binding) continue;
                uint32_t *decoded=vk_world_r16(w,nw,(unsigned)binding,&nw);
                if (decoded) {
                    if (original) free(w);
                    else original=w;
                    w=decoded;
                    rewritten|=1u<<binding;
                } else VKLOG("world R16 %016llx binding %d: no supported read", (unsigned long long)key,binding);
            }
        }
    }
    spv_io_locs(w, nw, &s->in_locs, &s->out_locs);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)nw * 4, w};
    VkResult vr = vkCreateShaderModule(V.dev, &ci, NULL, &s->mod);
    if (original) {
        if (vr == VK_SUCCESS) {
            s->world_r16=rewritten;
            VKLOG("world R16 %016llx stage %d binding mask %#x: %u filtered reads",
                  (unsigned long long)key,stage,rewritten,(nw-original_nw-12*__builtin_popcount(rewritten))/42);
            free(original);
        } else {
            VKLOG("world shader %016llx: R16 variant refused (%d), using original",
                  (unsigned long long)key,vr);
            free(w); w=original; nw=original_nw;
            ci.codeSize=(size_t)nw*4; ci.pCode=w;
            vr=vkCreateShaderModule(V.dev,&ci,NULL,&s->mod);
        }
    }
    s->spv = w; s->nspv = nw;
    // Use the final module, including any fragment rewrites. Unknown
    // accesses retain the full range, as do compute and other stages.
    if ((unsigned)stage<2) vk_cb_extents(w,nw,s->b,s->nbind,s->cbuf_extent);
    if (vr) { VKLOG("[RED] shader %016llx: vkCreateShaderModule %d", (unsigned long long)key, vr); free(w); free(s); nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu); return NULL; }
    // descriptor set layout: one entry per binding
    // The game's constant buffers and the driver segment are dynamic uniform buffers: their offset is given when the set is bound, so a set matches any draw's
    // with the same buffers (Unity updates a constant buffer before nearly every draw, and each update is a shadow at a new offset: NEO made a new set for
    // 94% of its draws, 5 ms a frame). Up to half the device's limit per stage, as the vertex and fragment sets share a pipeline layout. DM_VK_DYN_UBO=0: none.
    static int dyn_on = -1; if (dyn_on < 0) { const char *e = getenv("DM_VK_DYN_UBO"); dyn_on = !(e && !atoi(e)); }
    uint32_t dynmax = dyn_on ? V.props.limits.maxDescriptorSetUniformBuffersDynamic / 2 : 0;
    VkDescriptorSetLayoutBinding lb[96]; uint32_t nl = 0;
    for (int i = 0; i < s->nbind && nl < 96; i++) {
        const dmsv_bind *b = &s->b[i];
        int dyn = b->desc == RD_UBO && (b->kind == RK_CBUF || b->kind == RK_DRV) && b->count == 1 && (uint32_t)s->ndyn < dynmax;
        s->dyn[i] = (uint8_t)dyn; s->ndyn += dyn;
        lb[nl++] = (VkDescriptorSetLayoutBinding){b->binding, dyn ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : desc_type(b->desc), b->count ? b->count : 32, stage_flag(stage), NULL};
    }
    s->dsl = shader_layout(lb, nl);
    nvn_hm_put(&g_shaders, &hk, s);
    pthread_mutex_unlock(&g_sh_mu);
    return shader_memo_put(key,stage,s);
}
VkShaderModule vk_shader_guest_bilinear(vkshader_t *s) {
    if (!s || !s->guest_filter_certified) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_sh_mu);
    if (!s->guest_bilinear_attempted) {
        s->guest_bilinear_attempted = 1;
        size_t bytes = (size_t)s->nspv * sizeof *s->spv;
        uint32_t *code = malloc(bytes);
        if (code) {
            memcpy(code, s->spv, bytes);
            if (dm_guest_bilinear_patch(code, s->nspv)) {
                VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, code};
                VkShaderModule module = VK_NULL_HANDLE;
                if (vkCreateShaderModule(V.dev, &ci, NULL, &module) == VK_SUCCESS)
                    s->guest_bilinear = module;
            }
            free(code);
        }
    }
    VkShaderModule result = s->guest_bilinear;
    pthread_mutex_unlock(&g_sh_mu);
    return result;
}

// Integer texels. Maxwell's texture instructions return the texel's 32-bit words as they are, and the shader decides what they mean; the translator declares
// every sampled image as float, which matches only float views. A view of an integer format, or the stencil of a depth-stencil texture (DepthStencilMode
// STENCIL), must be read through a uint / int image in Vulkan, and Adreno converts the value otherwise. Xenoblade Chronicles 3 tags each pixel's material
// for its lighting from the stencil's bit 3 (shader 094f4afb9c876459 tests the raw word & 8): read as float, every tag was 0 and the lit scene was black.
// A variant of the module retypes those bindings' images to uint / int and bitcasts each texel read back to float, which gives the shader the raw words.
// Storage texel buffers too: a store (OpImageWrite) of a vec4 of floats into a retyped image is bitcast to the integer type first, so the words land as written.
// Final Fantasy Resonance (Unreal Engine 5.6) builds its particle index tables in R32UI buffers its compute shaders write through float images (812650f2ed1cba0d
// stores four floats of a uniform buffer); through the R32_UINT views its battle's haze and dust sprites (vertex shader fb570ef861debd17) drew nothing, with the
// variant they draw (a frame with that shader left out differs in those areas)
typedef struct { const uint32_t *w; uint32_t fn, bound, *at, *nt, nnt; struct { uint32_t old, kind, id; } map[64]; int nmap; } spvi;
static uint32_t spvi_find(const uint32_t *a, uint32_t lo, uint32_t hi, uint32_t op, const uint32_t *ops, uint32_t nops) {   // a declaration op with these operands (after the result id)
    for (uint32_t j = lo; j < hi;) { uint32_t m = a[j] >> 16; if (!m || m>hi-j) break; if ((a[j] & 0xffff) == op && m == nops + 2 && !memcmp(&a[j + 2], ops, nops * 4)) return a[j + 1]; j += m; }
    return 0;
}
static uint32_t spvi_decl(spvi *c, uint32_t op, const uint32_t *ops, uint32_t nops, int reuse) {   // an existing declaration, or a new one
    uint32_t id = reuse ? spvi_find(c->w, 5, c->fn, op, ops, nops) : 0; if (!id && reuse) id = spvi_find(c->nt, 0, c->nnt, op, ops, nops);
    if (id || c->nnt + nops + 2 > 4096 || c->bound==UINT32_MAX) return id;
    id = c->bound++; c->nt[c->nnt++] = (nops + 2) << 16 | op; c->nt[c->nnt++] = id; memcpy(&c->nt[c->nnt], ops, nops * 4); c->nnt += nops; return id;
}
static uint32_t spvi_scalar(spvi *c, uint32_t k) { uint32_t o[2] = {32, k - 1}; return spvi_decl(c, 21, o, 2, 1); }   // OpTypeInt 32, unsigned (kind 1) / signed (2)
enum { SPVI_R32 = 4 };
static uint32_t spvi_component(spvi *c, uint32_t kind) {
    uint32_t k = kind & 3, width = 32;
    return k ? spvi_scalar(c, k) : spvi_decl(c, 22, &width, 1, 1);
}
static uint32_t spvi_vec4(spvi *c, uint32_t k) { uint32_t o[2] = {spvi_component(c, k), 4}; return o[0]?spvi_decl(c, 23, o, 2, 1):0; }
// the type for old with its image's sampled type made uint / int: images, sampled images, arrays of them, pointers to those
static uint32_t spvi_type(spvi *c, uint32_t old, uint32_t k) {
    for (int j = 0; j < c->nmap; j++) if (c->map[j].old == old && c->map[j].kind == k) return c->map[j].id;
    // c->bound grows as new IDs are allocated; the original ID table does not.
    uint32_t i = old < c->w[3] ? c->at[old] : 0; if (!i) return 0;
    uint32_t n = c->w[i] >> 16, op = c->w[i] & 0xffff, d[12]; if (n > 12 || n < 3) return 0; memcpy(d, &c->w[i + 2], (n - 2) * 4);
    if (op == 25 && n >= 9) {
        if (!(d[0] = spvi_component(c, k))) return 0;
        // A formatted buffer image needs the exact format of its view as
        // well as the scalar class. Particle table shaders can bind the
        // same slot to R32_UINT or R32_SINT across dispatches.
        if (k & SPVI_R32) {
            if (d[1] != 5 || d[5] != 2) return 0;  // DimBuffer, storage
            const uint32_t format[] = {3, 33, 24}; // R32f, R32ui, R32i
            d[6] = format[k & 3];
        }
    }
    else if (op == 27 || op == 28 || op == 29) { if (!(d[0] = spvi_type(c, d[0], k))) return 0; }                  // OpTypeSampledImage, OpTypeArray, OpTypeRuntimeArray
    else if (op == 32 && n == 4) { if (!(d[1] = spvi_type(c, d[1], k))) return 0; }                                // OpTypePointer
    else return 0;
    uint32_t id = spvi_decl(c, op, d, n - 2, op != 28 && op != 29); if (!id) return 0;
    if (c->nmap < 64) c->map[c->nmap++] = (typeof(c->map[0])){old, k, id};
    return id;
}
static uint32_t *spv_int_images(const uint32_t *w, uint32_t nw, const uint16_t *bind, const uint8_t *kind, int nb, uint32_t *onw) {
    if (!onw) return NULL;
    *onw=0;
    if (!w || nw<5 || w[0]!=0x07230203u || !w[3] || nb<0 || nb>64 ||
        (nb && (!bind || !kind)) || (uint64_t)w[3]+nw+4096>UINT32_MAX) return NULL;
    spvi c = {.w = w, .fn = nw, .bound = w[3]};
    for (uint32_t i=5;i<nw;) {
        uint32_t n=w[i]>>16,op=w[i]&0xffff;
        if (!n || n>nw-i) return NULL;
        if ((op>=19 && op<=39 && n<2) || (op==59 && n<4)) return NULL;
        if (op==54 && c.fn==nw) c.fn=i;
        i+=n;
    }
    if (c.fn==nw) return NULL;
    uint64_t fwords=(uint64_t)(nw-c.fn)*2+16;
    if (fwords>UINT32_MAX || fwords>SIZE_MAX/4) return NULL;
    uint32_t base=c.bound;
    c.at=calloc(base,sizeof *c.at);c.nt=malloc(4096*4);
    uint8_t *taint=calloc(base,1);
    uint32_t *fb=malloc((size_t)fwords*4),nf=0,*mv=malloc(1024*4),nmv=0;
    if (!c.at || !c.nt || !taint || !fb || !mv) {
        free(c.at);free(c.nt);free(taint);free(fb);free(mv);return NULL;
    }
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op >= 19 && op <= 39 && w[i + 1] < base) c.at[w[i + 1]] = i;   // OpType*
        if (op == 71 && n >= 4 && w[i + 2] == 33) for (int k = 0; k < nb; k++) if (w[i + 3] == bind[k] && w[i + 1] < base) taint[w[i + 1]] = kind[k];   // OpDecorate Binding
        i += n; }
    // the functions, rewritten apart: every new type they need is known before the declarations are written
    int ok = 1;
    for (uint32_t i = 5; i < c.fn && ok;) { uint32_t n = w[i] >> 16;   // the retyped variables, with their new pointer types
        if ((w[i] & 0xffff) == 59 && w[i + 2] < base && taint[w[i + 2]]) { uint32_t t = spvi_type(&c, w[i + 1], taint[w[i + 2]]); if (!t || nmv + n > 1024) ok = 0; else { memcpy(&mv[nmv], &w[i], n * 4); mv[nmv + 1] = t; nmv += n; } }
        i += n; }
    for (uint32_t i = c.fn; i < nw && ok;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) { ok = 0; break; }
        if ((uint64_t)nf+n+4>fwords) {ok=0;break;}
        uint32_t *x = &fb[nf]; memcpy(x, &w[i], n * 4); nf += n;
        uint32_t src = n >= 4 ? w[i + 3] : 0, k = src && src < base ? taint[src] : 0;
        if (op == 99 && n >= 4 && w[i + 1] < base && taint[w[i + 1]]) {   // ImageWrite: keep the original 32-bit components across a type change
            uint32_t kk = taint[w[i + 1]], tx = w[i + 3], tt = 0;
            for (uint32_t j = 5; j < nw;) {
                uint32_t m = w[j] >> 16, jo = w[j] & 0xffff;
                if (!m) break;
                if ((j >= c.fn || (jo >= 41 && jo <= 52)) && m >= 3 &&
                    w[j + 1] < base && c.at[w[j + 1]] && w[j + 2] == tx) {
                    tt = w[j + 1]; break;
                }
                j += m;
            }
            uint32_t ti = tt ? c.at[tt] : 0, ci = ti && (w[ti] & 0xffff) == 23 && w[ti] >> 16 == 4 && w[ti + 3] == 4 && w[ti + 2] < base ? c.at[w[ti + 2]] : 0;
            uint32_t vector = spvi_vec4(&c, kk);
            if (!ci || !vector || ((w[ci] & 0xffff) != 21 && (w[ci] & 0xffff) != 22) || w[ci + 2] != 32) { ok = 0; break; }
            if (tt == vector) { i += n; continue; }
            uint32_t r2 = c.bound++; nf -= n; fb[nf++] = 4u << 16 | 124; fb[nf++] = vector; fb[nf++] = r2; fb[nf++] = tx;   // OpBitcast
            x = &fb[nf]; memcpy(x, &w[i], n * 4); x[3] = r2; nf += n;
        } else if (k && (op == 61 || op == 65 || op == 66 || op == 83 || op == 100 || op == 86)) {   // Load, AccessChain, InBoundsAccessChain, CopyObject, Image, SampledImage
            uint32_t t = spvi_type(&c, x[1], k); if (!t) { ok = 0; break; } x[1] = t; if (x[2] < base) taint[x[2]] = (uint8_t)k;
        } else if (k && (op == 87 || op == 88 || op == 91 || op == 92 || op == 95 || op == 96 || op == 98)) {   // Sample{Implicit,Explicit}Lod, SampleProj*, Fetch, Gather, Read: a vec4 of the integer type, bitcast back
            uint32_t ft = x[1], r = x[2], r2 = c.bound++;
            if (!(x[1]=spvi_vec4(&c,k))) {ok=0;break;}
            x[2]=r2;
            fb[nf++] = 4u << 16 | 124; fb[nf++] = ft; fb[nf++] = r; fb[nf++] = r2;   // OpBitcast
        }
        i += n; }
    uint32_t *o = NULL, no = 5;
    uint64_t words=(uint64_t)c.fn+c.nnt+nmv+nf+8;
    if (ok && c.nnt<4096 && words<=UINT32_MAX && words<=SIZE_MAX/4 &&
        (o=malloc((size_t)words*4))) {
        memcpy(o,w,20);o[3]=c.bound;
        for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16; if (!((w[i] & 0xffff) == 59 && w[i + 2] < base && taint[w[i + 2]])) { memcpy(&o[no], &w[i], n * 4); no += n; } i += n; }
        memcpy(&o[no], c.nt, c.nnt * 4); no += c.nnt; memcpy(&o[no], mv, nmv * 4); no += nmv; memcpy(&o[no], fb, nf * 4); no += nf;
        *onw = no;
    }
    free(c.at); free(c.nt); free(taint); free(fb); free(mv);
    return o;
}
// A variant of a fragment shader that writes gl_FragDepth = gl_FragCoord.z before each return of its entry point (DepthReplacing): the same depth, tested after the
// shader instead of by Adreno's early culling (gfx_vk_exec.c fdz says when). NULL when the shader writes its depth already or the module is not as expected
static uint32_t *spv_frag_depth(const uint32_t *w, uint32_t nw, uint32_t *onw) {
    if (!onw) return NULL;
    *onw=0;
    if (!w || nw<5 || w[0]!=0x07230203u || !w[3]) return NULL;
    spvi c = {.w = w, .fn = nw, .bound = w[3]};
    uint32_t ep = 0, epfn = 0, firsttype = 0, coord = 0, c2 = 0;
    // Check function bodies too, before allocating or copying rewritten words.
    uint32_t nret=0;
    for (uint32_t i=5;i<nw;) {
        uint32_t n=w[i]>>16,op=w[i]&0xffff;
        if (!n || n>nw-i || (op==54 && n!=5) || ((op==56 || op==253) && n!=1)) return NULL;
        if (op==253) ++nret;
        i+=n;
    }
    if ((uint64_t)w[3]+4096+2ull*nret+3>UINT32_MAX) return NULL;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 15) { if (ep || n < 4 || n>65533 || w[i + 1] != 4 || !w[i+2] || w[i+2]>=w[3]) return NULL; ep = i; epfn = w[i + 2]; }   // one entry point, a Fragment one
        if (op == 16 && n >= 3 && w[i + 2] == 9) return NULL;   // EarlyFragmentTests: do not change explicit guest ordering
        if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 22) return NULL;   // BuiltIn FragDepth: written already
        if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 15) coord = w[i + 1];   // BuiltIn FragCoord
        if (!firsttype && ((op >= 19 && op <= 39) || (op >= 41 && op <= 52) || op == 59)) firsttype = i;   // the first type, constant or variable: the annotations end here
        if (op == 54) { c.fn = i; break; }   // the first OpFunction
        i += n; }
    if (!ep || !firsttype || c.fn == nw || coord>=w[3]) return NULL;
    c.nt = malloc(4096 * 4);
    if (!c.nt) return NULL;
    uint32_t o32[1] = {32}; uint32_t f32 = spvi_decl(&c, 22, o32, 1, 1), i32 = spvi_scalar(&c, 2);
    uint32_t ov4[2] = {f32, 4}; uint32_t v4 = spvi_decl(&c, 23, ov4, 2, 1);
    uint32_t op1[2] = {1, v4}, op2[2] = {1, f32}, op3[2] = {3, f32}; uint32_t pin4 = spvi_decl(&c, 32, op1, 2, 1), pinf = spvi_decl(&c, 32, op2, 2, 1), poutf = spvi_decl(&c, 32, op3, 2, 1);
    if (!f32 || !i32 || !v4 || !pin4 || !pinf || !poutf || c.nnt + 16 > 4096) { free(c.nt); return NULL; }
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16; if ((w[i] & 0xffff) == 43 && n == 4 && w[i + 1] == i32 && w[i + 3] == 2) c2 = w[i + 2]; i += n; }   // OpConstant int 2
    if (!c2) { c2 = c.bound++; c.nt[c.nnt++] = 4u << 16 | 43; c.nt[c.nnt++] = i32; c.nt[c.nnt++] = c2; c.nt[c.nnt++] = 2; }
    int newcoord = !coord; if (newcoord) { coord = c.bound++; c.nt[c.nnt++] = 4u << 16 | 59; c.nt[c.nnt++] = pin4; c.nt[c.nnt++] = coord; c.nt[c.nnt++] = 1; }   // OpVariable Input
    uint32_t dv = c.bound++; c.nt[c.nnt++] = 4u << 16 | 59; c.nt[c.nnt++] = poutf; c.nt[c.nnt++] = dv; c.nt[c.nnt++] = 3;   // OpVariable Output
    uint64_t words=(uint64_t)nw+c.nnt+16+12ull*nret;
    if (words>UINT32_MAX || words>SIZE_MAX/sizeof(uint32_t)) {free(c.nt);return NULL;}
    uint32_t *o = malloc((size_t)words*sizeof *o), no = 5;
    if (!o) {free(c.nt);return NULL;}
    memcpy(o, w, 20);
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16;
        if (i == firsttype) { uint32_t d[8] = {4u << 16 | 71, dv, 11, 22, 4u << 16 | 71, coord, 11, 15}; memcpy(&o[no], d, (newcoord ? 8 : 4) * 4); no += newcoord ? 8 : 4; }   // BuiltIn FragDepth (FragCoord)
        if (i == ep) { o[no++] = (n + 1 + newcoord) << 16 | 15; memcpy(&o[no], &w[i + 1], (n - 1) * 4); no += n - 1; o[no++] = dv; if (newcoord) o[no++] = coord;   // the entry point lists them
                       o[no++] = 3u << 16 | 16; o[no++] = epfn; o[no++] = 12; }   // OpExecutionMode DepthReplacing
        else { memcpy(&o[no], &w[i], n * 4); no += n; }
        i += n; }
    memcpy(&o[no], c.nt, c.nnt * 4); no += c.nnt;
    int in_ep = 0;
    for (uint32_t i = c.fn; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 54) in_ep = w[i + 2] == epfn; else if (op == 56) in_ep = 0;   // OpFunction / OpFunctionEnd
        if (op == 253 && in_ep) { uint32_t a = c.bound++, b = c.bound++, x[12] = {5u << 16 | 65, pinf, a, coord, c2, 4u << 16 | 61, f32, b, a, 3u << 16 | 62, dv, b};   // AccessChain .z, Load, Store
                                  memcpy(&o[no], x, sizeof x); no += 12; }
        memcpy(&o[no], &w[i], n * 4); no += n; i += n; }
    o[3] = c.bound; *onw = no; free(c.nt); return o;
}
// DM_VK_SPV_DIR=<dir> with DM_VK_SPV_ALT=1 (live, debugging): pipelines made while it is on use <dir>/<key>.spv in place of the bundle's code where the file
// exists (same bindings), so two compilations of a shader can be compared in one run: the translator's module through spirv-opt, its GLSL through glslc...
static VkShaderModule alt_module(vkshader_t *s) {
    const char *dir = getenv("DM_VK_SPV_DIR"); char path[512]; if (!dir) return s->mod;
    snprintf(path, sizeof path, "%s/%016llx.spv", dir, (unsigned long long)s->key); FILE *f = fopen(path, "rb"); if (!f) return s->mod;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); uint32_t *w = n > 20 && !(n & 3) ? malloc((size_t)n) : NULL; VkShaderModule m = s->mod;
    if (w && fread(w, 1, (size_t)n, f) == (size_t)n) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)n, w};
        for (uint32_t i = 5, nw = (uint32_t)(n / 4); i < nw;) { uint32_t k = w[i] >> 16; if (!k) break; if ((w[i] & 0xffff) == 71 && k >= 4 && w[i + 2] == 34) w[i + 3] = (uint32_t)s->set; i += k; }   // the stage's set, as at load
        if (vkCreateShaderModule(V.dev, &ci, NULL, &m)) m = s->mod; else VKLOG("shader %016llx: alternative code from %s", (unsigned long long)s->key, path); }
    free(w); fclose(f); return m;
}
// A fragment shader's dual-source variant (gfx_vk_exec.c pkey dual): its output at location 1 becomes location 0, index 1, the second source of target 0's blend.
// NULL when it has no output at location 1, or outputs past it (one dual-source attachment at most: maxFragmentDualSrcAttachments)
static uint32_t *spv_dual(const uint32_t *w, uint32_t nw, uint32_t *onw) {
    if (!onw) return NULL;
    *onw=0;
    if (!w || nw<5 || w[0]!=0x07230203u || !w[3] ||
        nw>UINT32_MAX-4u || (size_t)nw>SIZE_MAX/sizeof(uint32_t)-4u) return NULL;
    uint32_t bound=w[3],fn=nw,at=0,v1=0,v0=0;
    uint8_t *out=calloc(bound,1);
    if (!out) return NULL;
    // Validate the whole instruction stream, even the function bodies
    // that will be copied verbatim. Only global outputs are candidates.
    for (uint32_t i=5;i<nw;) {
        uint32_t n=w[i]>>16,op=w[i]&0xffff;
        if (!n || n>nw-i) goto reject;
        if (op==54 && fn==nw) fn=i;
        if (i<fn && op==59 && n>=4 && w[i+3]==3) {
            if (!w[i+2] || w[i+2]>=bound) goto reject;
            out[w[i+2]]=1;
        }
        i+=n;
    }
    if (fn==nw) goto reject;
    for (uint32_t i=5;i<fn;) {
        uint32_t n=w[i]>>16,op=w[i]&0xffff;
        if (op==71 && n==4 && w[i+1]<bound && out[w[i+1]]) {
            if (w[i+2]==32) goto reject; // no pre-existing output Index
            if (w[i+2]==30) {
                if (w[i+3]==0 && !v0) v0=w[i+1];
                else if (w[i+3]==1 && !v1) {at=i;v1=w[i+1];}
                else goto reject; // ambiguous or additional locations
            }
        }
        i+=n;
    }
    if (!at || !v0 || v0==v1) goto reject;
    free(out);
    uint32_t *o=malloc(((size_t)nw+4)*sizeof *o);
    if (!o) return NULL;
    memcpy(o,w,(size_t)(at+4)*4);o[at+3]=0;
    o[at+4]=4u<<16|71;o[at+5]=v1;o[at+6]=32;o[at+7]=1;
    memcpy(o+at+8,w+at+4,(size_t)(nw-at-4)*4);
    *onw=nw+4;return o;
reject:
    free(out);return NULL;
}
// Shader objects live for the device lifetime. Keep the common variants
// inline; overflow entries own their module and remain reachable by exact key.
// Entries are immutable after release publication under g_variant_mu.
// Acquire readers may return exact positive or negative hits without that lock.
// Misses recheck under the mutex before building; entries are never removed.
struct vk_shader_variant_extra {
    uint64_t um,im,r32;uint32_t xo;int fd;VkShaderModule mod;
    struct vk_shader_variant_extra *next;
};
static int shader_variant_find(vkshader_t *s,uint64_t um,uint64_t im,uint64_t r32,uint32_t xo,int fd,VkShaderModule *out) {
    const int count=__atomic_load_n(&s->nvar,__ATOMIC_ACQUIRE);
    for(int i=0;i<count;i++) if(s->var[i].um==um&&s->var[i].im==im&&s->var[i].r32==r32&&s->var[i].xo==xo&&s->var[i].fd==fd) {
        *out=s->var[i].mod;return 1;
    }
    for(struct vk_shader_variant_extra *v=__atomic_load_n(&s->extra_variants,__ATOMIC_ACQUIRE);v;v=v->next)
        if(v->um==um&&v->im==im&&v->r32==r32&&v->xo==xo&&v->fd==fd) {*out=v->mod;return 1;}
    return 0;
}
static VkShaderModule shader_variant_publish(vkshader_t *s,uint64_t um,uint64_t im,uint64_t r32,uint32_t xo,int fd,VkShaderModule m) {
    const int count=__atomic_load_n(&s->nvar,__ATOMIC_RELAXED);
    if(count<(int)(sizeof s->var/sizeof s->var[0])) {
        s->var[count]=(typeof(s->var[0])){um,im,r32,xo,fd,m};
        __atomic_store_n(&s->nvar,count+1,__ATOMIC_RELEASE);return m;
    }
    struct vk_shader_variant_extra *v=malloc(sizeof *v);
    if(!v) {
        // No pipeline has consumed this newly built variant yet. Do not
        // leak it or destroy the borrowed base module on metadata failure.
        if(m&&m!=s->mod) vkDestroyShaderModule(V.dev,m,NULL);
        VKLOG("[RED] shader variant cache metadata allocation failed");
        return VK_NULL_HANDLE;
    }
    *v=(struct vk_shader_variant_extra){um,im,r32,xo,fd,m,__atomic_load_n(&s->extra_variants,__ATOMIC_RELAXED)};
    __atomic_store_n(&s->extra_variants,v,__ATOMIC_RELEASE);return m;
}
static VkShaderModule vk_shader_module_(vkshader_t *s, uint64_t um, uint64_t im, uint64_t r32, uint32_t xo, int fd);
VkShaderModule vk_shader_module(vkshader_t *s, uint64_t um, uint64_t im, uint64_t r32, uint32_t xo, int fd) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    VkShaderModule m = vk_shader_module_(s, um, im, r32, xo, fd); if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[3] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } return m; }
static VkShaderModule vk_shader_module_(vkshader_t *s, uint64_t um, uint64_t im, uint64_t r32, uint32_t xo, int fd) {
    unsigned position=(s->stage==0 || s->stage==2)?((unsigned)fd>>2)&0x1fff:0;
    uint32_t fu = (uint32_t)fd >> 8 & 255u, fi = (uint32_t)fd >> 16 & 255u;
    int dual = fd >> 1 & 1; fd &= 1;   // bits 8..23: integer attachment locations
    if (s->stage != 1) fu = fi = 0;
    const uint64_t typed=um|im|r32;
    if (dual && s->stage != 1) dual = 0;
    if (!s->spv) return (typed || dual || fu || fi || position) ? VK_NULL_HANDLE : s->mod;
    if (fu | fi) {
        uint32_t fm;
        // An unavailable classification is not proof of integer outputs.
        // Refuse this request without publishing a permanent failed variant.
        if (!nx_spv_float_outputs_cached(&s->float_outputs_cache,s->spv,s->nspv,&fm)) return VK_NULL_HANDLE;
        fu &= fm; fi &= fm;
    }
    if (fu | fi) xo &= ~(1u << 31); // never use an unchecked alternate module for an integer target
    if (fd && (s->stage != 1 || s->depth_repl)) fd = 0;
    if (fd || dual || typed || position) xo &= ~(1u << 31); // required variants take precedence over debug alternate code
    const int required=!!(typed || dual || fu || fi || position);
    if (!(um | im | r32 | xo | (uint32_t)fd | (uint32_t)dual | fu | fi | position)) return s->mod;
    int variant = (int)(position<<2) | fd | (dual << 1) | (int)(fu << 8) | (int)(fi << 16);
    if (xo == 1u << 31) {   // DM_VK_SPV_ALT
        pthread_mutex_lock(&g_variant_mu);
        VkShaderModule m;
        if (!shader_variant_find(s,0,0,0,xo,0,&m))
            m=shader_variant_publish(s,0,0,0,xo,0,alt_module(s));
        pthread_mutex_unlock(&g_variant_mu);return m;
    }
    xo &= ~(1u << 31);
    VkShaderModule cached;
    if (shader_variant_find(s,um,im,r32,xo,variant,&cached)) return cached;
    pthread_mutex_lock(&g_variant_mu);
    if (shader_variant_find(s,um,im,r32,xo,variant,&cached)) {pthread_mutex_unlock(&g_variant_mu);return cached;}
    uint16_t bind[64]; uint8_t kind[64]; int nb = 0;
    for (int i = 0; i < s->nbind && i < 64; i++) if ((um | im | r32) >> i & 1) {
        bind[nb] = s->b[i].binding;
        kind[nb++] = (um >> i & 1 ? 1 : im >> i & 1 ? 2 : 0) | (r32 >> i & 1 ? SPVI_R32 : 0);
    }
    // A reflected binding index outside the shader cannot be retyped.
    const unsigned reflected=s->nbind>0?(unsigned)s->nbind:0;
    if ((reflected<64 && (typed>>reflected)) || (typed && !nb)) {
        shader_variant_publish(s,um,im,r32,xo,variant,VK_NULL_HANDLE);
        pthread_mutex_unlock(&g_variant_mu);return VK_NULL_HANDLE;
    }
    uint32_t nw = s->nspv, *w = nb ? spv_int_images(s->spv, s->nspv, bind, kind, nb, &nw) : NULL;
    // Integer resource types must match the bound image view. Refusing a
    // failed required variant is safer than submitting a mismatched module.
    VkShaderModule m = required ? VK_NULL_HANDLE : s->mod;
    if (xo && (w || !nb)) { uint32_t n2 = 0, *w2 = spv_add_outputs(w ? w : s->spv, nw, xo, &n2); free(w); w = w2; nw = n2;
        if (w && s->stage == 0) { uint32_t n3 = 0, *w3 = spv_vs_init(w, nw, &n3); if (w3) { free(w); w = w3; nw = n3; } } }   // the added outputs start as (0, 0, 0, 1) too
    if (position && (w || !(nb || xo))) {
        uint32_t n2=0,*w2=dm_spv_position(w?w:s->spv,nw,position,&n2);
        free(w); w=w2; nw=n2;
        if (!w) VKLOG("[RED] shader %016llx: unsupported Position interface for transform %#x",
                      (unsigned long long)s->key,position);
    }
    if (fd && (w || !(nb || xo))) {
        uint32_t n2=0,*w2=spv_frag_depth(w?w:s->spv,nw,&n2);
        if (w2) {free(w);w=w2;nw=n2;}
        else {VKLOG("[RED] shader %016llx: optional fragment-depth rewrite unavailable",(unsigned long long)s->key);fd=0;}
    }
    if (dual && (w || !(nb || xo || fd))) { uint32_t n2 = 0, *w2 = spv_dual(w ? w : s->spv, nw, &n2); free(w); w = w2; nw = n2; }
    if (fu | fi) {
        char why[160] = {0}; size_t n2 = 0;
        uint32_t *w2 = (w || !(nb || xo || fd || dual)) ?
            nx_spv_fout_retype(w ? w : s->spv, nw, fu, fi, &n2, why, sizeof why) : NULL;
        free(w); w = w2; nw = (uint32_t)n2;
        if (!w) {
            VKLOG("[RED] shader %016llx: cannot retype integer outputs %#x/%#x: %s", (unsigned long long)s->key, fu, fi, why[0]?why:"prior variant failed");
            shader_variant_publish(s,um,im,r32,xo,variant,VK_NULL_HANDLE);
            pthread_mutex_unlock(&g_variant_mu); return VK_NULL_HANDLE;
        }
        VKLOG("shader %016llx: retyped integer outputs %#x/%#x", (unsigned long long)s->key, fu, fi);
    }
    if (w) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)nw * 4, w};
        if (vkCreateShaderModule(V.dev, &ci, NULL, &m)) { m = required ? VK_NULL_HANDLE : s->mod; VKLOG("[RED] shader %016llx: its variant was refused (bindings %#llx / %#llx, outputs %#x, fragment depth %d, dual source %d)", (unsigned long long)s->key, (unsigned long long)um, (unsigned long long)im, xo, fd, dual); }
        else VKLOG("shader %016llx: variant for bindings %#llx (uint texels) %#llx (int texels), R32 storage %#llx, outputs added %#x, fragment depth written %d, dual source %d", (unsigned long long)s->key, (unsigned long long)um, (unsigned long long)im, (unsigned long long)r32, xo, fd, dual);
        free(w); }
    else VKLOG("[RED] shader %016llx: no variant could be made (bindings %#llx / %#llx, outputs %#x, fragment depth %d, dual source %d)", (unsigned long long)s->key, (unsigned long long)um, (unsigned long long)im, xo, fd, dual);
    m=shader_variant_publish(s,um,im,r32,xo,variant,m);
    pthread_mutex_unlock(&g_variant_mu);
    return m;
}
// Static support, zero and disabled-attribute buffers. Maxwell supplies (0,0,0,1) for disabled generic attributes; its register words are float bit patterns even when a shader reads them as integers.
static VkBuffer static_buf(int which) {
    static VkBuffer b[3]; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    { VkBuffer r = __atomic_load_n(&b[which], __ATOMIC_ACQUIRE); if (r) return r; }   // made already: no lock (every draw binds them)
    pthread_mutex_lock(&mu);
    if (!b[which]) {
        VkBuffer nb; VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &nb)); VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, nb, &req);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VkDeviceMemory m; VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, nb, m, 0));
        void *p; VKCHK(vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)); memset(p, 0, 65536);
        if (which == 0) nx_rs_support_init(p); // identical native support buffer contents
        if (which == 2) ((float *)p)[3] = 1.0f;   // Odyssey's depth pre-pass reads an absent attribute's .w as its flower displacement weight; zero disagrees with the material pass and leaves stale colour.
        __atomic_store_n(&b[which], nb, __ATOMIC_RELEASE);   // published once filled
    }
    pthread_mutex_unlock(&mu);
    return b[which];
}
VkBuffer vk_support_buffer(void) { return static_buf(0); }
int vk_shader_resolution_binding(const vkshader_t *s, unsigned binding, unsigned *slot, unsigned *flags) {
    if (!s || !slot || !flags || !s->refl_extra_len) return 0;
    return nx_rs_ref_find(s->c1 + s->c1_len, s->refl_extra_len, binding, slot, flags);
}
int vk_shader_resolution_support(const vkshader_t *s, float target_scale,
                                 const vk_rs_sample_scale *samples, unsigned count,
                                 VkDescriptorBufferInfo *out) {
    if (!s || !out || (count && !samples) || count > 72 ||
        !(target_scale >= 0.5f && target_scale <= 2.0f)) return 0;
    int scaled = target_scale != 1.0f;
    for (unsigned i=0; i<count; i++) {
        if (!(samples[i].scale >= 0.5f && samples[i].scale <= 2.0f)) return 0;
        scaled |= samples[i].scale != 1.0f;
    }
    if (!scaled) { *out = (VkDescriptorBufferInfo){vk_support_buffer(), 0, 65536}; return 1; }
    // Slot zero is fixed by the translation ABI. Only per-texture scale
    // indices require the optional reflection trailer.
    if ((count && !s->refl_extra_len) || !vk_sub_open() || (s->stage != 0 && s->stage != 1 && s->stage != 5) ||
        (target_scale != 1.0f && s->stage != 1)) return 0;
    int support = 0;
    for (int i=0; i<s->nbind; i++) if (s->b[i].kind == RK_SUPPORT) support = 1;
    if (!support) return 0;
    uint8_t data[NX_RS_SUPPORT_BYTES], occupied[NX_RS_SCALE_SLOTS] = {0};
    nx_rs_support_init(data);
    if (!nx_rs_support_set(data, 0, target_scale)) return 0;
    for (unsigned i=0; i<count; i++) {
        unsigned slot, flags;
        if (samples[i].scale == 1.0f) continue;
        if (!vk_shader_resolution_binding(s, samples[i].binding, &slot, &flags) ||
            slot >= NX_RS_SCALE_SLOTS || !slot || occupied[slot] ||
            (flags & (NX_RS_REF_UNSUPPORTED | NX_RS_REF_WRITES)) ||
            !nx_rs_support_set(data, slot, samples[i].scale)) return 0;
        occupied[slot] = 1;
    }
    VkBuffer buf; VkDeviceSize off;
    void *dst = vk_scratch(sizeof data, V.props.limits.minUniformBufferOffsetAlignment, &buf, &off);
    if (!dst) return 0;
    memcpy(dst, data, sizeof data);
    *out = (VkDescriptorBufferInfo){buf, off, sizeof data};
    return 1;
}
VkBuffer vk_zero_buffer(void) { return static_buf(1); }
VkBuffer vk_default_attribute_buffer(void) { return static_buf(2); }
// a shader's c1 constants: copied once into a buffer of their own (the bundle bytes do not change; the reflection is never compressed)
void vk_shader_c1(vkshader_t *s, VkBuffer *buf, VkDeviceSize *off, VkDeviceSize *len) {
    if (!s->c1_len) { *buf = vk_zero_buffer(); *off = 0; *len = 65536; return; }
    if (!s->c1_buf) {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (s->c1_len + 255) & ~255u, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &s->c1_buf)); VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, s->c1_buf, &req);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VkDeviceMemory m; VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, s->c1_buf, m, 0));
        void *p; VKCHK(vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)); memset(p, 0, bi.size); memcpy(p, s->c1, s->c1_len);
    }
    *buf = s->c1_buf; *off = 0; *len = (s->c1_len + 255) & ~255u;
}
// pipeline layouts by the set layouts of their stages (an empty layout fills the sets of absent stages)
VkPipelineLayout vk_pipeline_layout(VkDescriptorSetLayout sets[5], int nsets) {
    static VkDescriptorSetLayout empty; static nvn_hmap cache = {.klen = 5 * sizeof(VkDescriptorSetLayout)}; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    // Layouts in the global cache are immutable and retained for the runtime's
    // lifetime. Single-set lookups (notably compute) can reuse a local result
    // without contending with background pipeline compilation.
    static __thread struct { VkDescriptorSetLayout key; VkPipelineLayout layout; } memo[64];
    unsigned slot = 0;
    int single = nsets == 1 && sets[0] != VK_NULL_HANDLE;
    if (single) {
        slot = (unsigned)(((uint64_t)(uintptr_t)sets[0] * 0x9e3779b97f4a7c15ull) >> 58);
        if (memo[slot].key == sets[0] && memo[slot].layout) return memo[slot].layout;
    }
    // Alternating graphics stage combinations also reuse immutable layouts.
    // Key only the active prefix, retaining the caller's unused tail.
    static __thread struct { VkDescriptorSetLayout key[5], empty; VkPipelineLayout layout; int count; } multi[32];
    VkDescriptorSetLayout original[5];
    unsigned mslot = 0;
    int multiple = nsets >= 2 && nsets <= 5;
    if (multiple) {
        size_t bytes = (size_t)nsets * sizeof *sets;
        mslot = (unsigned)(nvn_hm_hash(sets, (uint32_t)bytes) >> 59);
        if (multi[mslot].layout && multi[mslot].count == nsets && !memcmp(multi[mslot].key, sets, bytes)) {
            for (int i = 0; i < nsets; i++) if (!sets[i]) sets[i] = multi[mslot].empty;
            return multi[mslot].layout;
        }
        memcpy(original, sets, bytes);
    }
    pthread_mutex_lock(&mu);
    if (!empty) { VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; VKCHK(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &empty)); }
    VkDescriptorSetLayout k[5]; for (int i = 0; i < 5; i++) { k[i] = i < nsets && sets[i] ? sets[i] : (i < nsets ? empty : VK_NULL_HANDLE); if (i < nsets) sets[i] = k[i]; }   // absent stages get the empty layout (the caller allocates their sets from it)
    VkPipelineLayout pl = nvn_hm_get(&cache, k);
    if (!pl) {
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, (uint32_t)nsets, k};
        VKCHK(vkCreatePipelineLayout(V.dev, &ci, NULL, &pl)); nvn_hm_put(&cache, k, pl);
    }
    pthread_mutex_unlock(&mu);
    if (single && pl) { memo[slot].key = sets[0]; memo[slot].layout = pl; }
    if (multiple && pl) {
        memcpy(multi[mslot].key, original, (size_t)nsets * sizeof *sets);
        multi[mslot].count = nsets; multi[mslot].empty = empty; multi[mslot].layout = pl;
    }
    return pl;
}
