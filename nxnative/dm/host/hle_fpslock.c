// Engine frame limits kept in game memory (FPSLocker's evaluate_write entries): some engines cap their own frame rate with a value the host can raise. The target is the profile's
// fps_target (DM_FPS_TARGET overrides; 0 = leave the game's own limit), the same key that drives Tears of the Kingdom's frame step (loader.c install_fps_state). Called on every present
// (hle_nvn.c); the game sets the values after boot and may set them again, so each is written whenever it differs. Fixed addresses: each row runs only on the main build it was found in (AGENTS.md).
// A port can also bring rows of its own from a FPSLocker config of its main build (DM_FPS_LOCKS, "Imported rows" below)
#include "hle.h"
#include "ue_fixed_policy.h"
#include "ue_pool_policy.h"
#include <mach/mach.h>
#include <sys/mman.h>
#if defined(__ANDROID__)
#include <stdatomic.h>
#include "sparking_fps_policy.h"
#endif

// What a field holds: the frame rate as a float or int32, vsyncs per frame (60 / frame rate) as an int32, or the frame time in milliseconds or seconds as a float. Copies: consecutive copies of the value
// (Unreal keeps one for the game thread, one for the render thread). A row with no pointer (ptr_off 0) has its field at main + field: a constant in main's read-only data, which the loader
// leaves writable (the image's data block on iOS too, loader.c map_image).
// At 60 a frame time gets MS_MARGIN less than the vsync: such a limiter counts from the frame's start, and the work after it (the GPU fence wait, the next frame's start) adds to the
// period, so frames at exactly 16.667 ms came 0.11 ms late each on the Mac (59.6 fps, every 150th frame shown two vsyncs). Slightly shorter, the host's present pacing sets the pace
// (the acquire waits): Luigi's Mansion 3's display interval p99 18.69 → 16.67 ms, 60.0 fps. Not at 30: with present_interval display the presents follow every vsync and hold no
// frame for two, so a shorter time showed some frames for one (30.4 fps); 30 writes the game's own 33.333 ms
enum { FPS_F32, VSYNCS_I32, MS_F32, SEC_F32, FPS_I32 };
#define MS_MARGIN 0.5f
static float ms_want(int fps) { return 1000.0f / (float)fps - (fps == 60 ? MS_MARGIN : 0); }
static const struct { const char *build, *what; uint64_t ptr_off; uint32_t field; uint8_t kind, copies; uint32_t ptr2; } k_locks[] = {   // ptr2: a second pointer at that object + ptr2 (an IL2CPP class's static fields), 0 = none
    // Pokemon Brilliant Diamond 1.3.0: Unity's Application.targetFrameRate. Its icall registration (main+0xe34e60) resolves to main+0xdc8e70 -> +0x5fa640,
    // which stores w0 at main+0x4afc868; the getter at +0x5fa630 reads the same int32. The game sets 30 when entering the field; display pacing alone does not remove that cap.
    // From seedds/nxnative ecbeae164c
    { "94ceae325c205c4b9d6f7235552f28fd", "Unity targetFrameRate", 0, 0x4afc868, FPS_I32, 1, 0 },
    // Monster Hunter Rise 16.0.2: RE Engine's frame limit, a float at [main+0x1295b3f0]+0x434 (the pointer is a global in main's bss). The frame loop (main+0x6b106c8) sleeps until
    // [+0x430] / [+0x434] sixtieths of a second have passed ([+0x430] = 60) and steps the game by the time that really passed (+0x41c), so a higher limit runs the game faster in frames
    // at the same speed. The game sets 30 after boot; it also asks for present interval 2, which the profile's present_interval display ignores.
    // From masagrator's FPSLocker config for this build (FPSLocker-Warehouse, patches/0100B04011742000/C9A3DD7702075ECD.yaml)
    { "c9a3dd7702075ecd90101f4555389582", "RE Engine frame limit", 0x1295b3f0, 0x434, FPS_F32, 1 },
    // Octopath Traveler 0 1.0.5: Unreal Engine 5's console variables t.MaxFPS (the game thread's frame limit: it sleeps until 1 / t.MaxFPS has passed and steps the game by the time that
    // really passed) and rhi.SyncInterval (vsyncs per present: the RHI's present interval). Each is a TAutoConsoleVariable in main's bss (vtable, the console object, then at +0x10 the pointer to
    // its value: the game thread's copy, then the render thread's). The game's config sets t.MaxFPS 30 ([ConsoleVariables] of DefaultEngine.ini; FrameRateLimit=30 of SwitchGameUserSettings.ini
    // sets it again) and rhi.SyncInterval 2 (SwitchDeviceProfiles.ini), so the game asks for present interval 2. Found from the names' references in the static constructors that register them
    // (main+0x2ca6524, main+0x1026e54; RegisterConsoleVariable, then AsVariableFloat / AsVariableInt stored at +0x10)
    { "9fe60a212cff9b9a3656ab63d4f882e5", "Unreal t.MaxFPS", 0x7c738d0 + 0x10, 0, FPS_F32, 2 },
    { "9fe60a212cff9b9a3656ab63d4f882e5", "Unreal rhi.SyncInterval", 0x7b32690 + 0x10, 0, VSYNCS_I32, 2 },
    // Octopath Traveler 0 1.0.5 (Chinese release): the same engine and the same console variables as the rows above, in its own main build (the engine's data 0x3000 bytes higher): t.MaxFPS
    // (main+0x7c768d0) and rhi.SyncInterval (main+0x7b35690). Found from the names' references (UTF-16) in the same static constructors (main+0x2ca6524, main+0x1026e54)
    { "e3e401c28d9fd3b1f9e033bb7bb31d42", "Unreal t.MaxFPS", 0x7c768d0 + 0x10, 0, FPS_F32, 2 },
    { "e3e401c28d9fd3b1f9e033bb7bb31d42", "Unreal rhi.SyncInterval", 0x7b35690 + 0x10, 0, VSYNCS_I32, 2 },
    // DRAGON QUEST XI S 1.0.4: Unreal Engine 4.18's t.MaxFPS and nvn.SyncInterval (the Switch RHI's present interval), the same TAutoConsoleVariable layout. The game's config sets
    // FrameRateLimit=30 (DefaultGameUserSettings.ini) and nvn.SyncInterval=2 (JackGame/Config/Switch/SwitchEngine.ini). Found from the names' references (UTF-32, as the engine's TCHAR on
    // the Switch) in the static constructors: main+0x1e7f98 (TAutoConsoleVariable<float> constructor main+0x6ee0e0, AsVariableFloat stored at +0x10) and main+0x21c00c
    { "1719aabfa5eae42b132b65770b871288", "Unreal t.MaxFPS", 0x8501c38 + 0x10, 0, FPS_F32, 2 },
    { "1719aabfa5eae42b132b65770b871288", "Unreal nvn.SyncInterval", 0x85270b8 + 0x10, 0, VSYNCS_I32, 2 },
    // DRAGON QUEST VII Reimagined 1.2.0: Unreal Engine 4.27's t.MaxFPS and rhi.SyncInterval, the same layout (names in UTF-16, the engine's TCHAR in this build). The game's config sets
    // FrameRateLimit=30 (DefaultGameUserSettings.ini, SwitchGameUserSettings.ini) and rhi.syncinterval=2 (SwitchDeviceProfiles.ini). Registered at main+0x4a61b40 (float, AsVariableFloat
    // stored at +0x10) and main+0x36164f4 (int, AsVariableInt at +0x10)
    { "f7ec03e4cb9de3bd8319d4e899d2e9cc", "Unreal t.MaxFPS", 0x7f41908 + 0x10, 0, FPS_F32, 2 },
    { "f7ec03e4cb9de3bd8319d4e899d2e9cc", "Unreal rhi.SyncInterval", 0x7dedf38 + 0x10, 0, VSYNCS_I32, 2 },
    // FINAL FANTASY RESONANCE 1.0.1: Unreal Engine 5.6.1's t.MaxFPS and rhi.SyncInterval, the same layout (names in UTF-16). The engine's Switch device profile sets rhi.syncinterval=2
    // (BaseSwitchDeviceProfiles.ini). Registered at main+0x33a4dec (float, IConsoleManager slot 2; AsVariableFloat stored at +0x10) and main+0x149e0bc (int, slot 1; AsVariableInt at +0x10)
    { "84e182f72ee1da4f477804bd05b54c15", "Unreal t.MaxFPS", 0x8c29af0 + 0x10, 0, FPS_F32, 2 },
    { "84e182f72ee1da4f477804bd05b54c15", "Unreal rhi.SyncInterval", 0x8adca10 + 0x10, 0, VSYNCS_I32, 2 },
    // FINAL FANTASY RESONANCE 1.0.1 (Asian release): the same engine and the same console variables as the rows above, in its own main build (at the same addresses): t.MaxFPS (main+0x8c29af0)
    // and rhi.SyncInterval (main+0x8adca10). Found from the names' references (UTF-16) in the same static constructors (main+0x33a4dec, main+0x149e0bc)
    { "b7f965b9d7227db8e29f04e84ea7331b", "Unreal t.MaxFPS", 0x8c29af0 + 0x10, 0, FPS_F32, 2 },
    { "b7f965b9d7227db8e29f04e84ea7331b", "Unreal rhi.SyncInterval", 0x8adca10 + 0x10, 0, VSYNCS_I32, 2 },
    // Luigi's Mansion 3 1.4.0: Next Level Games' frame limiter. At the end of each frame the main thread calls the frame callbacks (main+0xb7c308) with the milliseconds since the frame
    // started; the limiter (main+0x7a3e70) runs jobs or sleeps until 33.333 ms have passed, the float at main+0x13c94dc (read only there, at main+0x7a3ea8 and main+0x7a3f18), and the game
    // steps by the time that really passed. The game asks for present interval 2 too, which the profile's present_interval display ignores; both are needed
    { "79e5950ffa85acf63e28c9aec051eac2", "NLG frame limiter target", 0, 0x13c94dc, MS_F32, 1 },
    // Graveyard Keeper 2 1.0.4: Unity 6's vsync count and frame time, globals in main's data. Its vsync-count setter (main+0xd47310) stores the count (at least 1) at main+0x7d869d8 and
    // count / 60 seconds at main+0x7d869e4, which the frame pacing (main+0xd587f4) waits for 0.9 of after the last vsync; the game sets 2. Found from masagrator's FPSLocker config for
    // 1.0.2 (FPSLocker-Warehouse, patches/0100005027A18000/D8AEEEB4E7F1AB63.yaml: the same two fields, 1 / 62 s at 60), whose reference bytes occur once in this build's data
    { "1d69f09fc684a7d1cbd778b90a5df1e5", "Unity vsync count", 0, 0x7d869d8, VSYNCS_I32, 1 },
    { "1d69f09fc684a7d1cbd778b90a5df1e5", "Unity frame time", 0, 0x7d869e4, SEC_F32, 1 },
    // Advance Wars 1+2: Re-Boot Camp 1.0.0: Unity 2020.2's OnDemandRendering.renderFrameInterval, an IL2CPP static int: main+0x481b2f8 holds the class (Il2CppClass), whose +0xb8 points to its
    // static fields, the interval first. The game sets 1 in the menus and 2 in battle (Unity then renders every second frame: 30 fps, the frame's work 33 ms with the CPU and GPU idle).
    // From masagrator's FPSLocker config for this build (FPSLocker-Warehouse, patches/0100300012F2A000/320A17744AEFD67F.yaml, which writes -1); 1 renders every frame as well.
    // The host's log of that config on the Y700 read 1 at the title and 2 in the first training battle
    { "320a17744aefd67fec5738ca0c629795", "Unity render frame interval", 0x481b2f8, 0, VSYNCS_I32, 1, 0xb8 },
};
#define NLOCKS ((int)(sizeof k_locks / sizeof k_locks[0]))
#if defined(__ANDROID__)
// The main module is immutable after loader.c seals its executable mapping.
// Cache the result only after the exact main has been mapped and activated.
static int sparking_fps_live(void) {
    static _Atomic int checked;
    int status = atomic_load(&checked);
    if (status) return status > 0;
    for (int i = 0; i < g_nmod; ++i) {
        const module_t *m = &g_mod[i];
        if (strcmp(m->name,"main") || strcmp(m->build_id,DM_SPARKING_FPS_BUILD) ||
            !m->loaded || !m->base) continue;
        int valid = dm_sparking_fps_verify(m->build_id,m->base,m->size,m->text_end);
        int expected = 0;
        if (atomic_compare_exchange_strong(&checked,&expected,valid ? 1 : -1)) {
            if (valid) LOG("[fps] Sparking ZERO: 11/11 executable timing cuts verified; live 30/40/60/uncapped host pacing; 60 Hz battle substeps retained");
            else LOG("[RED] [fps] Sparking ZERO: missing or mismatched executable timing cuts; live FPS unavailable; recompile the game");
        }
        return atomic_load(&checked) > 0;
    }
    return 0;
}
#endif
// Live selection requires validated CVar pairs or a verified variable-time
// executable patch. FPSLocker rows alone cannot be interpolated to 40.
int dm_fps_lock_supported(void) {
#if defined(__ANDROID__)
    if (dm_zelda_elapsed_supported() || sparking_fps_live()) return 1;
#endif
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main"))
        for (int k = 0; k < NLOCKS; k++)
            if (k_locks[k].kind == FPS_F32 && strstr(k_locks[k].what, "Unreal") &&
                !strcmp(g_mod[i].build_id, k_locks[k].build)) return 1;
    return 0;
}
__attribute__((weak)) int dm_graphics_target_fps(void) { return 0; }
static int rd(uint64_t a, void *out, size_t n);
// Optional, explicitly configured UE5 screen-percentage CVar. The exact
// registration offset MUST be established for this game's main build; unlike
// t.MaxFPS it has not yet been validated in FFRS. Never scan and overwrite
// guessed variables or silently claim a postprocess blit is internal scaling.
// DM_UE_SCREENPCT_OFF: main-relative offset of the TAutoConsoleVariable object
// (whose +0x10 points to two float copies). Restricted to FFRS build IDs.
static uint64_t ue_screenpct_values(void) {
    const char *env = getenv("DM_UE_SCREENPCT_OFF");
    if (!env || !*env) return 0;
    char *end; uint64_t off = strtoull(env, &end, 0);
    if (end == env || *end || !off) return 0;
    for (int i = 0; i < g_nmod; i++) {
        module_t *m = &g_mod[i];
        if (strcmp(m->name, "main") ||
            (strcmp(m->build_id, "84e182f72ee1da4f477804bd05b54c15") &&
             strcmp(m->build_id, "b7f965b9d7227db8e29f04e84ea7331b"))) continue;
        if (off + 0x18 < off || off + 0x18 > m->size) return 0;
        uint64_t ptr = 0; float values[2];
        if (!rd((uint64_t)(uintptr_t)(m->base + off + 0x10), &ptr, sizeof ptr) || !ptr ||
            !rd(ptr, values, sizeof values)) return 0;
        // Both UE console-variable copies must look like percentages. This
        // guards malformed offsets from clobbering unrelated pointers/fields.
        if (!(values[0] >= 40 && values[0] <= 200 &&
              values[1] >= 40 && values[1] <= 200)) return 0;
        return ptr;
    }
    return 0;
}
int dm_ue_screenpct_supported(void) { return ue_screenpct_values() != 0; }
void dm_ue_screenpct_apply(float percent) {
    uint64_t ptr = ue_screenpct_values(); if (!ptr) return;
    for (int i = 0; i < 2; i++) {
        float *p = (float *)(uintptr_t)(ptr + i * sizeof(float));
        dm_guest_write_prepare(p, sizeof *p);
        memcpy(p, &percent, sizeof percent);
    }
    static int notices;
    if (notices++ < 8) LOG("[graphics] UE r.ScreenPercentage %.0f%% (validated CVar offset override)", percent);
}


static int rd(uint64_t a, void *out, size_t n) { vm_size_t got = 0; return a >= 0x1000 && vm_read_overwrite(mach_task_self(), (vm_address_t)a, n, (vm_address_t)out, &got) == KERN_SUCCESS && got == n; }
// the same, for the debug reads (peek, memdump): pages mapped but not readable that way, a GPU memory pool shared with the device (Android's zero-copy pools are
// dma-buf mappings, which process_vm_readv refuses: Pokémon Legends: Z-A's culling counters), are copied directly once msync says they are mapped
static int rd_dbg(uint64_t a, void *out, size_t n) {
    if (rd(a, out, n)) return 1;
    uint64_t pg = a & ~0xfffull; if (a < 0x1000 || msync((void *)(uintptr_t)pg, (a + n - pg + 0xfff) & ~0xfffull, MS_ASYNC)) return 0;
    memcpy(out, (const void *)(uintptr_t)a, n); return 1;
}

// Imported rows (DM_FPS_LOCKS: fpslock.tsv in an Android port's data pack, written by porter/fpslocker.py): the memory writes of the community's FPSLocker config of this main
// build (masagrator's FPSLocker-Warehouse, its ALL_FPS entries), whose expressions the porter evaluated for 30 and 60. A row: the value type, main offsets (all but the last name
// a pointer), the values at 30 and at 60 (consecutive copies), and a compare that must hold for the write (type, offsets, operator, value; "-" = always). As FPSLocker does, every
// row is written on every present whatever the field holds (when it differs: no plausibility window, the configs are made for that); a pointer that is 0 or unreadable skips the
// row this time. The rows above win for their builds
enum { T_I8, T_I16, T_I32, T_I64, T_U8, T_U16, T_U32, T_U64, T_F32, T_F64, T_N };
static const char *const k_tname[T_N] = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float", "double"};
static const uint8_t k_tsize[T_N] = {1, 2, 4, 8, 1, 2, 4, 8, 4, 8};
enum { IMP_MAX = 64, IMP_CHAIN = 8, IMP_COPIES = 16 };
typedef struct { int n; int64_t off[IMP_CHAIN]; } imp_chain;
static struct { char what[32]; uint8_t type, ncopy, ctype, cop; imp_chain a, c; uint64_t v[2][IMP_COPIES], cv; } g_imp[IMP_MAX];   // v[0]: at 30 fps, v[1]: at 60; cop 0 = no compare
static int g_nimp;
static int imp_type(const char *s) { for (int t = 0; t < T_N; t++) if (!strcmp(s, k_tname[t])) return t; return -1; }
static int imp_chain_parse(char *s, imp_chain *c) {   // "0x7a642d8" or "0x1ba1a90,0x80,-0x4"
    c->n = 0;
    for (char *tok; c->n < IMP_CHAIN && (tok = strsep(&s, ",")); ) { char *end; c->off[c->n++] = strtoll(tok, &end, 0); if (end == tok || *end) return 0; }
    return c->n > 0 && !s;
}
static int imp_value(const char *s, int t, uint64_t *bits) {   // one number of type t as its bits, zero-extended
    char *end; *bits = 0;
    if (t == T_F32) { float f = strtof(s, &end); memcpy(bits, &f, 4); }
    else if (t == T_F64) { double d = strtod(s, &end); memcpy(bits, &d, 8); }
    else { uint64_t v = t >= T_U8 ? strtoull(s, &end, 0) : (uint64_t)strtoll(s, &end, 0); *bits = k_tsize[t] == 8 ? v : v & ((1ull << 8 * k_tsize[t]) - 1); }
    return end != s && !*end;
}
static int imp_values(char *s, int t, uint64_t *out) {   // "1,1": the copies; their count, 0 when malformed
    int n = 0;
    for (char *tok; (tok = strsep(&s, ",")); ) { if (n == IMP_COPIES || !imp_value(tok, t, &out[n])) return 0; n++; }
    return n;
}
static void imp_load(const char *build) {
    const char *path = getenv("DM_FPS_LOCKS"); if (!path || !*path) return;
    FILE *f = fopen(path, "r"); if (!f) { LOG("[RED] DM_FPS_LOCKS=%s: cannot open it; the game keeps its frame limit", path); return; }
    char line[1024]; int ln = 0, ok = 0;
    while (fgets(line, sizeof line, f)) {
        ln++; line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        if (!strncmp(line, "build\t", 6)) { if (!(ok = !strcmp(line + 6, build))) { LOG("[RED] %s: rows for main build %s, the game's is %s; not used", path, line + 6, build); break; } continue; }
        if (!ok) { LOG("[RED] %s:%d: a row before the build line; not used", path, ln); break; }
        if (g_nimp == IMP_MAX) { LOG("[RED] %s: more than %d rows; the rest left out", path, IMP_MAX); break; }
        char *s = line, *fld[6]; int nf = 0;
        while (nf < 6 && (fld[nf] = strsep(&s, "\t"))) nf++;
        typeof(g_imp[0]) *r = &g_imp[g_nimp]; memset(r, 0, sizeof *r);
        int t = nf == 6 && !s ? imp_type(fld[1]) : -1, n30 = 0, n60 = 0;
        if (t >= 0) { r->type = (uint8_t)t; n30 = imp_values(fld[3], t, r->v[0]); n60 = imp_values(fld[4], t, r->v[1]); }
        int good = t >= 0 && imp_chain_parse(fld[2], &r->a) && n30 && n30 == n60;
        if (good && strcmp(fld[5], "-")) {   // "<type> <offsets> <operator> <value>"
            static const char *const ops[] = {"<", "<=", ">", ">=", "==", "!="}; char *c = fld[5], *ct = strsep(&c, " "), *co = strsep(&c, " "), *op = strsep(&c, " "), *cv = c;
            int ctp = ct ? imp_type(ct) : -1; good = ctp >= 0 && co && op && cv && imp_chain_parse(co, &r->c) && imp_value(cv, ctp, &r->cv);
            if (good) { r->ctype = (uint8_t)ctp; for (int k = 0; k < 6; k++) if (!strcmp(op, ops[k])) r->cop = (uint8_t)(k + 1); good = r->cop != 0; }
        }
        if (!good) { LOG("[RED] %s:%d: not a row of type, offsets, values at 30 and 60, compare; left out", path, ln); continue; }
        r->ncopy = (uint8_t)n30; snprintf(r->what, sizeof r->what, "%s", fld[0]); g_nimp++;
    }
    fclose(f);
    if (g_nimp) LOG("main: %d frame limit write(s) from %s (FPSLocker-Warehouse config)", g_nimp, path);
}
static uint64_t imp_addr(uint8_t *base, const imp_chain *c) {   // main + off[0], then through each pointer; 0 = a pointer not there yet
    uint64_t a = (uint64_t)(uintptr_t)base + (uint64_t)c->off[0];
    for (int k = 1; k < c->n; k++) { uint64_t p; if (!rd(a, &p, sizeof p) || !p) return 0; a = p + (uint64_t)c->off[k]; }
    return a;
}
static int imp_holds(uint8_t *base, int i) {
    typeof(g_imp[0]) *r = &g_imp[i]; if (!r->cop) return 1;
    uint64_t a = imp_addr(base, &r->c), bits = 0; int t = r->ctype;
    if (!a || !rd(a, &bits, k_tsize[t])) return 0;
    int cmp;   // the field against the value, by the type's order
    if (t == T_F32 || t == T_F64) { double x, y; if (t == T_F32) { float fx, fy; memcpy(&fx, &bits, 4); memcpy(&fy, &r->cv, 4); x = fx; y = fy; } else { memcpy(&x, &bits, 8); memcpy(&y, &r->cv, 8); } cmp = x < y ? -1 : x > y; }
    else if (t >= T_U8) cmp = bits < r->cv ? -1 : bits > r->cv;
    else { int sh = 64 - 8 * k_tsize[t]; int64_t x = (int64_t)(bits << sh) >> sh, y = (int64_t)(r->cv << sh) >> sh; cmp = x < y ? -1 : x > y; }
    switch (r->cop) { case 1: return cmp < 0; case 2: return cmp <= 0; case 3: return cmp > 0; case 4: return cmp >= 0; case 5: return cmp == 0; default: return cmp != 0; }
}
static void imp_tick(uint8_t *base, int target) {
    static int nlog[IMP_MAX];
    for (int i = 0; i < g_nimp; i++) {
        typeof(g_imp[0]) *r = &g_imp[i]; int sz = k_tsize[r->type];
        if (!imp_holds(base, i)) continue;
        uint64_t a = imp_addr(base, &r->a); if (!a) continue;
        for (int c = 0; c < r->ncopy; c++) {
            uint64_t cur = 0, want = r->v[target == 60][c]; uint8_t *p = (uint8_t *)(uintptr_t)(a + (uint64_t)c * (uint64_t)sz);
            if (!rd((uint64_t)(uintptr_t)p, &cur, (size_t)sz)) break;
            if (cur == want) continue;
            dm_guest_write_prepare(p, (size_t)sz); memcpy(p, &want, (size_t)sz);
            if (nlog[i] < 8) { nlog[i]++; LOG("main: %s (%s at %#llx%s) %#llx → %#llx (%d fps)", r->what, k_tname[r->type], (unsigned long long)(a - (uint64_t)(uintptr_t)base),
                                              r->a.n > 1 ? " through pointers" : "", (unsigned long long)cur, (unsigned long long)want, target); }
        }
    }
}

static int ue_writable(uint64_t addr, size_t len) {
    vm_address_t at = (vm_address_t)addr; vm_size_t sz = 0;
    vm_region_basic_info_data_64_t info; mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t port = 0;
    int result = vm_region_64(mach_task_self(), &at, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &port);
#if defined(__APPLE__)
    if (port) mach_port_deallocate(mach_task_self(), port);
#endif
    return result == KERN_SUCCESS && at <= addr && addr - at <= sz && sz - (addr - at) >= len &&
           (info.protection & VM_PROT_WRITE) && !(info.protection & VM_PROT_EXECUTE);
}

static int ue_cvar_valid(const module_t *m, uint64_t off) {
    return off && !(off & 7) && off >= m->data_off && m->key_page_off <= m->size &&
           off <= m->key_page_off && m->key_page_off - off >= 24;
}
// CVar objects keep the pointer to the game/render thread values at +0x10.
// Only change plausible values; reread registration after permission setup.
static void ue_cvar_tick(const module_t *m, uint64_t off, int interval, int target, const char *name) {
    uint64_t obj, again;
    uint32_t cur[2], bits;
    if (!ue_cvar_valid(m, off) || (target != 30 && target != 40 && target != 60)) return;
    uint64_t slot = (uint64_t)(uintptr_t)(m->base + off + 16);
    if (!rd(slot, &obj, sizeof obj) || !obj || (obj & 3) || obj > UINT64_MAX - sizeof cur ||
        !rd(obj, cur, sizeof cur)) return;
    if (interval) {
        if (cur[0] > 4 || cur[1] > 4) return;
        bits = target == 30 ? 2u : 1u;
    } else {
        float a, b, desired = (float)target;
        memcpy(&a, &cur[0], 4); memcpy(&b, &cur[1], 4);
        if (!((a == 0 || (a >= 10 && a <= 120)) && (b == 0 || (b >= 10 && b <= 120)))) return;
        memcpy(&bits, &desired, 4);
    }
    if (cur[0] == bits && cur[1] == bits) return;
    uint32_t *dst = (uint32_t *)(uintptr_t)obj;
    dm_guest_write_prepare(dst, sizeof cur);
    if (!ue_writable(obj, sizeof cur) || !rd(slot, &again, sizeof again) || again != obj) return;
    __atomic_store_n(dst, bits, __ATOMIC_RELAXED); __atomic_store_n(dst+1, bits, __ATOMIC_RELAXED);
    static unsigned notices;
    if (notices++ < 24) LOG("main: detected Unreal %s -> %d (%d FPS)", name, interval ? (int)bits : target, target);
}

// The fixed simulation step is not the same as a presentation interval or an
// uncapped t.MaxFPS. Only use metadata from this main's offline detector.
static void ue_fixed_tick(const module_t *m, int target) {
    uint64_t obj, flag_off = m->ue_fixed_flag >> 8, addr;
    uint8_t flags; float cur;
    if (!rd((uint64_t)(uintptr_t)(m->base + m->ue_fixed_ptr), &obj, sizeof obj) ||
        !obj || obj > UINT64_MAX - 0x4000 || (obj & 7) ||
        !rd(obj + flag_off, &flags, sizeof flags) ||
        !(flags & (uint8_t)m->ue_fixed_flag)) return;
    addr = obj + m->ue_fixed_field;
    if (!rd(addr, &cur, sizeof cur) ||
        !ue_fixed_should_write(flags, (uint8_t)m->ue_fixed_flag, cur, target)) return;
    uint32_t *p = (uint32_t *)(uintptr_t)addr;
    dm_guest_write_prepare(p, sizeof *p);
    if (!ue_writable(addr, sizeof *p)) return;
    // Recheck the global and flag after permission preparation.
    uint64_t again; uint8_t flag_now;
    if (!rd((uint64_t)(uintptr_t)(m->base + m->ue_fixed_ptr), &again, sizeof again) || again != obj ||
        !rd(obj + flag_off, &flag_now, sizeof flag_now) || !(flag_now & (uint8_t)m->ue_fixed_flag)) return;
    float f = (float)target; uint32_t bits; memcpy(&bits, &f, sizeof bits);
    __atomic_store_n(p, bits, __ATOMIC_RELAXED);
    static unsigned notices;
    if (notices++ < 8) LOG("main: Unreal FixedFrameRate %g -> %d (fixed simulation rate)", cur, target);
}

// Independent of the FPS selection: a texture pool override must never
// enable a timing override or require the game to have a known FPS lock.
static void ue_pool_tick(void) {
    static int target = -2;
    static const module_t *m;
    static unsigned notices;
    if (target == -2) {
        target = ue_pool_target(getenv("DM_UE_TEXTURE_POOL"));
        if (target < 0) {
            LOG("[RED] DM_UE_TEXTURE_POOL: expected 0..%d MiB; leaving the game's pool", UE_POOL_MAX_MIB);
            target = 0;
        }
        if (!target) return;
        for (int i = 0; i < g_nmod; i++)
            if (!strcmp(g_mod[i].name, "main") && ue_cvar_valid(&g_mod[i], g_mod[i].ue_cvar_pool)) m = &g_mod[i];
        if (!m) {
            LOG("[RED] Unreal r.Streaming.PoolSize: no validated metadata; recompile required for override");
            target = 0;
            return;
        }
        LOG("main: Unreal texture pool opt-in floor %d MiB (no automatic raise)", target);
    }
    if (target <= 0 || !m) return;
    uint64_t slot = (uint64_t)(uintptr_t)(m->base + m->ue_cvar_pool + 16), obj, again;
    int32_t cur[2];
    if (!rd(slot, &obj, sizeof obj) || !obj || (obj & 3) ||
        obj > UINT64_MAX - sizeof cur || !rd(obj, cur, sizeof cur)) return;
    if (!ue_pool_raise(cur[0], target) && !ue_pool_raise(cur[1], target)) return;
    int32_t *dst = (int32_t *)(uintptr_t)obj;
    dm_guest_write_prepare(dst, sizeof cur);
    if (!ue_writable(obj, sizeof cur) || !rd(slot, &again, sizeof again) || again != obj) return;
    // CAS prevents overwriting a concurrently raised or engine-managed pool.
    for (int c = 0; c < 2; ++c) {
        int32_t expected = cur[c];
        if (ue_pool_raise(expected, target) &&
            __atomic_compare_exchange_n(dst + c, &expected, (int32_t)target, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED) && notices++ < 8)
            LOG("main: Unreal texture pool (%s thread) %d -> %d MiB", c ? "render" : "game", cur[c], target);
    }
}

void dm_fps_lock_tick(void) {
    ue_pool_tick();
#if defined(__ANDROID__)
    if (dm_zelda_elapsed_supported()) {
        // Raw menu selection, not the temporary movie cap. The guest stub
        // applies its own movie flag; the host's effective pacing mirrors it.
        int dm_menu_rate(void);
        dm_zelda_elapsed_sync(dm_menu_rate());
        return;
    }
#endif
    static int state = -2, rows[NLOCKS], nrow, nlog[NLOCKS], target; static uint8_t *base; static const char *src; static const module_t *fixed, *automatic;
    if (state == -1) return;
    if (state == -2) {
        state = -1;
#if defined(__ANDROID__)
        // The verified variable-time patch owns simulation. Never write
        // FixedFrameRate or change the battle step to the display target.
        if (sparking_fps_live()) return;
#endif
        for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
            for (int k = 0; k < NLOCKS; k++) if (!strcmp(g_mod[i].build_id, k_locks[k].build)) { rows[nrow++] = k; base = g_mod[i].base; }
            if (nrow && getenv("DM_FPS_LOCKS")) LOG("main: the host's own frame limit rows for this build; %s not used", getenv("DM_FPS_LOCKS"));
            else if (!nrow) { imp_load(g_mod[i].build_id); if (g_nimp) base = g_mod[i].base; }
            const module_t *m = &g_mod[i];
            if (!nrow && !g_nimp && !m->fps_state_off && m->key_page_off <= m->size) {
                if (ue_fixed_metadata_valid(m->ue_fixed_ptr, m->ue_fixed_field, m->ue_fixed_flag, m->data_off, m->key_page_off))
                    fixed = m;
                // Interval alone is not sufficient evidence that changing FPS is safe.
                if (fixed || ue_cvar_valid(m, m->ue_cvar_fps)) automatic = m;
            }
        }
        if (!nrow && !g_nimp && !automatic) return;
        const char *e = getenv("DM_FPS_TARGET"); int t = e ? atoi(e) : DM_GAME_FPS_TARGET; src = e ? "DM_FPS_TARGET" : "game profile fps_target";
        if (t != 0 && t != 30 && t != 60 && !(automatic && t == 40)) { LOG("[RED] DM_FPS_TARGET=%s: must be 0, 30 or 60; leaving the game's frame limit", e); t = 0; }
        if (!t) { for (int r = 0; r < nrow; r++) LOG("main: %s left as the game sets it (%s)", k_locks[rows[r]].what, src);
                  if (g_nimp) LOG("main: %d FPSLocker write(s) left out (%s 0)", g_nimp, src); }
        if (fixed) LOG("main: detected Unreal fixed simulation rate (target %d; only while bUseFixedFrameRate is set)", t);
        target = t; state = 0;
    }
    // The Android graphics menu owns an atomic 30/40/60 target. A changed
    // value is read before the next guest present and rewrites both Unreal
    // copies even after a level load changes them. Other titles keep env policy.
    int live = dm_fps_lock_supported() ? dm_graphics_target_fps() : 0;
    int want = live ? live : target;
    const int unlocked = want == -1;
    if (!unlocked && want != 30 && want != 40 && want != 60) return;
    if (unlocked && !dm_fps_lock_supported()) return;
    if (g_nimp) { imp_tick(base, want == 40 ? 60 : want); return; }
    if (automatic) {
        if (fixed) ue_fixed_tick(fixed, want);
        ue_cvar_tick(automatic, automatic->ue_cvar_fps, 0, want, "profile FPS CVar");
        ue_cvar_tick(automatic, automatic->ue_cvar_rhi, 1, want, "rhi.SyncInterval");
        ue_cvar_tick(automatic, automatic->ue_cvar_nvn, 1, want, "nvn.SyncInterval");
        return;
    }
    target = want;
    for (int r = 0; r < nrow; r++) {
        int k = rows[r];
        if (unlocked && !strstr(k_locks[k].what, "Unreal")) continue;
        uint64_t obj = (uint64_t)(uintptr_t)base;
        if (k_locks[k].ptr_off && (!rd((uint64_t)(uintptr_t)(base + k_locks[k].ptr_off), &obj, sizeof obj) || !obj)) continue;   // not created yet
        if (k_locks[k].ptr2 && (!rd(obj + k_locks[k].ptr2, &obj, sizeof obj) || !obj)) continue;   // the class's static fields not allocated yet
        for (int c = 0; c < k_locks[k].copies; c++) {
            uint64_t a = obj + k_locks[k].field + 4 * (uint64_t)c; uint32_t cur, want; char was[16];
            if (!rd(a, &cur, sizeof cur)) break;
            if (k_locks[k].kind != VSYNCS_I32 && k_locks[k].kind != FPS_I32) {
                int ms = k_locks[k].kind == MS_F32 ? 1 : k_locks[k].kind == SEC_F32 ? 1000 : 0; float f, w = ms ? ms_want(target) / (float)ms : target == -1 ? 0.0f : (float)target; memcpy(&f, &cur, sizeof f); memcpy(&want, &w, sizeof want);
                if (cur == want || !(ms ? f * (float)ms >= 8 && f * (float)ms <= 100 :
                    (f >= 10 && f <= 120) ||
                    (f == 0 && strstr(k_locks[k].what, "Unreal t.MaxFPS")))) continue;   // 0 = valid UE uncapped cvar after registration   // already set, or not set yet (RE Engine: 6000 at boot; Unreal: 0 = no limit until the config sets it)
                snprintf(was, sizeof was, ms ? "%.3f ms" : "%g", ms ? f * (float)ms : f);
            } else {
                int fps = k_locks[k].kind == FPS_I32;
                want = fps ? (uint32_t)target : (target == -1 ? 0u : target == 30 ? 2u : 1u);   // 40 FPS has no integer 60 Hz interval; host paces at 25 ms
                if (cur == want || cur < (fps ? 10u : strstr(k_locks[k].what, "Unreal") ? 0u : 1u) || cur > (fps ? 120u : 4u)) continue;
                snprintf(was, sizeof was, "%u", cur);
            }
            uint32_t *p = (uint32_t *)(uintptr_t)a;
            dm_guest_write_prepare(p, sizeof *p); __atomic_store_n(p, want, __ATOMIC_RELAXED);
            if (nlog[k] < 8) { nlog[k]++; char now[24];
                if (k_locks[k].kind == MS_F32 || k_locks[k].kind == SEC_F32) snprintf(now, sizeof now, "%.3f ms (%d fps)", ms_want(target), target);
                else snprintf(now, sizeof now, "%u%s", k_locks[k].kind == FPS_F32 ? (target == -1 ? 0u : (unsigned)target) : want, k_locks[k].kind == FPS_F32 || k_locks[k].kind == FPS_I32 ? " fps" : " vsyncs");
                LOG("main: %s%s %s → %s (%s)", k_locks[k].what, k_locks[k].copies > 1 ? (c ? " (render thread)" : " (game thread)") : "", was, now, src); }
        }
    }
}

// The Mac's DM_CTL "cvarf <main offset> <value>" (hle_hid.c), for trying an Unreal console variable while the game runs: the TAutoConsoleVariable at main+offset holds at +0x10
// the pointer to its value, the game thread's copy then the render thread's; both are set to the float
void dm_ctl_cvar_f32(uint64_t off, float v) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
        uint64_t obj; if (!rd((uint64_t)(uintptr_t)(g_mod[i].base + off + 0x10), &obj, sizeof obj) || !obj) { LOG("DM_CTL: cvarf main+%#llx: no value pointer yet", (unsigned long long)off); return; }
        for (int c = 0; c < 2; c++) { float *p = (float *)(uintptr_t)(obj + 4 * (uint64_t)c); dm_guest_write_prepare(p, sizeof *p); *p = v; }
        LOG("DM_CTL: cvarf main+%#llx = %g (both copies at %#llx)", (unsigned long long)off, v, (unsigned long long)obj);
    }
}
// "peek <guest address> <count>": count floats (and their bits) from guest memory, read safely, to the log
void dm_ctl_peek(uint64_t a, int n) {
    for (int i = 0; i < n && i < 64; i += 4) {
        uint32_t w[4] = {0}; int k = n - i < 4 ? n - i : 4;
        if (!rd_dbg(a + 4 * (uint64_t)i, w, 4 * (size_t)k)) { LOG("DM_CTL: peek %#llx: not readable", (unsigned long long)(a + 4 * (uint64_t)i)); return; }
        float f[4]; memcpy(f, w, sizeof f);
        LOG("DM_CTL: peek %#llx: %g %g %g %g (%08x %08x %08x %08x)", (unsigned long long)(a + 4 * (uint64_t)i), f[0], f[1], f[2], f[3], w[0], w[1], w[2], w[3]);
    }
}
// "pokei <guest address> <value>": one 32-bit int written to guest memory (an engine's switch tried while the game runs, its address found from its registration)
void dm_ctl_poke_i32(uint64_t a, int32_t v) {
    uint32_t was; if (!rd_dbg(a, &was, 4)) { LOG("DM_CTL: pokei %#llx: not readable", (unsigned long long)a); return; }
    int32_t *p = (int32_t *)(uintptr_t)a; dm_guest_write_prepare(p, sizeof *p); *p = v;
    LOG("DM_CTL: pokei %#llx: %d → %d", (unsigned long long)a, (int32_t)was, v);
}
// "memdump <guest address> <bytes> <path>": guest memory to a file, read safely (stops at the first unreadable page)
void dm_ctl_memdump(uint64_t a, uint64_t n, const char *path) {
    FILE *f = fopen(path, "wb"); if (!f) { LOG("[RED] DM_CTL: memdump: cannot open %s", path); return; }
    static uint8_t buf[1 << 16]; uint64_t done = 0;
    while (done < n) { size_t k = n - done < sizeof buf ? (size_t)(n - done) : sizeof buf; if (!rd_dbg(a + done, buf, k)) break; fwrite(buf, 1, k, f); done += k; }
    fclose(f); LOG("DM_CTL: memdump %#llx: %llu of %llu bytes → %s", (unsigned long long)a, (unsigned long long)done, (unsigned long long)n, path);
}
// "cvari <main offset> <value>": the same for an int console variable
void dm_ctl_cvar_i32(uint64_t off, int32_t v) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
        uint64_t obj; if (!rd((uint64_t)(uintptr_t)(g_mod[i].base + off + 0x10), &obj, sizeof obj) || !obj) { LOG("DM_CTL: cvari main+%#llx: no value pointer yet", (unsigned long long)off); return; }
        for (int c = 0; c < 2; c++) { int32_t *p = (int32_t *)(uintptr_t)(obj + 4 * (uint64_t)c); dm_guest_write_prepare(p, sizeof *p); *p = v; }
        LOG("DM_CTL: cvari main+%#llx = %d (both copies at %#llx)", (unsigned long long)off, v, (unsigned long long)obj);
    }
}
