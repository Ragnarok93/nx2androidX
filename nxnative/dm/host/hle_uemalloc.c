// Unreal Engine's allocator on a host malloc zone. Octopath Traveler 0's engine allocator is an FMallocBinned3 constructed in place in nninitStartup; its constructor reserves 37 GB of
// address space (74 pools of 512 MB), which an iPhone cannot give (about 5 GB without the extended virtual addressing entitlement), and its pools are too uneven to shrink (CUTS in
// the game's patches.py: the constructor call is cut). The host puts this vtable in the object instead: every FMemory allocation reaches it through the object (FPlatformMemory::BaseAllocator returns it,
// and the thread-local storage allocator calls its Malloc / Free slots), and the guest's own trivial functions stay in the slots that do nothing.
// The FMalloc slots (the engine's FMalloc interface, measured from the vtable and the thread-local callbacks): 0-1 destructors, 2-5 FExec, 6 Malloc, 7 TryMalloc, 8 Realloc, 9 TryRealloc, 10 Free, 11 QuantizeSize, 12 GetAllocationSize, 13 Trim, 14 SetupTLSCachesOnCurrentThread,
// 15 ClearAndDisableTLSCachesOnCurrentThread, 16 InitializeStatsMetadata, 17 UpdateStats, 18 GetAllocatorStats, 19 DumpAllocatorStats, 20 IsInternallyThreadSafe, 21 ValidateHeap,
// 22 GetDescriptiveName, 23-25 OnMallocInitialized / OnPreFork / OnPostFork (the thread-local callbacks main+0x12e80 / main+0x12ec0 call +0x30 and +0x50).
// Unreal Engine 4.27 (DRAGON QUEST VII Reimagined) has one FExec slot and no fork callbacks: 0-1 destructors, 2 Exec, 3 Malloc, 4 TryMalloc, 5 Realloc, 6 TryRealloc, 7 Free, 8 QuantizeSize,
// 9 GetAllocationSize, 10 Trim, 11 SetupTLSCachesOnCurrentThread, 12 ClearAndDisableTLSCachesOnCurrentThread, 13 InitializeStatsMetadata, 14 UpdateStats, 15 GetAllocatorStats,
// 16 DumpAllocatorStats, 17 IsInternallyThreadSafe, 18 ValidateHeap, 19 GetDescriptiveName, 20 OnMallocInitialized (main+0x5e4c0e8: TryMalloc / TryRealloc call +0x18 / +0x28, GCreateMalloc
// calls +0x88 and +0xa0; Free is main+0x10, which reads the pool base as GetAllocationSize does). Its allocator object is made at run time (GCreateMalloc mallocs it), so the host puts the
// vtable in at an observation gate right after the cut constructor call (OBS in the game's patches.py, OBS_UE_MALLOC: x19 = the object)
// Unreal Engine 5.6 (FINAL FANTASY RESONANCE) adds MallocZeroed / TryMallocZeroed after Free and two TLS cache calls after the setup, and two cached-memory queries at the end: 0-1 destructors,
// 2-5 FExec, 6 Malloc, 7 TryMalloc, 8 Realloc, 9 TryRealloc, 10 Free, 11 MallocZeroed, 12 TryMallocZeroed, 13 QuantizeSize, 14 GetAllocationSize, 15 Trim, 16 SetupTLSCachesOnCurrentThread,
// 17 MarkTLSCachesAsUsedOnCurrentThread, 18 MarkTLSCachesAsUnusedOnCurrentThread, 19 ClearAndDisableTLSCachesOnCurrentThread, 20 InitializeStatsMetadata, 21 UpdateStats, 22 GetAllocatorStats,
// 23 DumpAllocatorStats, 24 IsInternallyThreadSafe, 25 ValidateHeap, 26 GetDescriptiveName, 27-29 OnMallocInitialized / OnPreFork / OnPostFork, 30-31 the free cached memory sizes (main+0x67df800;
// the base FMalloc vtable main+0x67dff48 has 0 for the three pure slots 6 / 8 / 10, its 7 / 9 call +0x30 / +0x40, and its 11 and 12 are one function: +0x30, then memset). The zeroed slots
// keep the guest's function, which calls Malloc through the vtable
// Fixed addresses: each row runs only on the main build it was found in (AGENTS.md)
#include "hle.h"
#include "ue_malloc_policy.h"
#include "ue_retire.h"
#include <pthread.h>
#include <malloc/malloc.h>
#include <stdatomic.h>

// Slot layouts: which slots the host fills and which do nothing (up to 6; 0 ends the list); the others keep the guest's own functions
enum { UE5, UE4_27, UE5_6, UE4_24, UE3 };
static const struct { int nslot, malloc_, try_malloc, realloc_, try_realloc, free_, quantize, get_size, nothing[6]; } k_lay[] = {
    [UE3] = { 25, 4, 0, 5, 0, 6, 3, 20, { 13, 21, 22 } }, // UE3 DWORD size ABI, Batman 1.0.5
    [UE5] = { 26, 6, 7, 8, 9, 10, 11, 12, { 13, 14, 15, 19 } },      // Trim, the TLS cache setup and teardown, DumpAllocatorStats
    [UE4_24] = { 18, 3, 0, 4, 0, 5, 6, 7, { 8, 9, 10, 14 } }, // no TryMalloc/TryRealloc in this ABI
    [UE4_27] = { 21, 3, 4, 5, 6, 7, 8, 9, { 10, 11, 12, 16 } },
    [UE5_6] = { 32, 6, 7, 8, 9, 10, 13, 14, { 15, 16, 17, 18, 19, 23 } },   // Trim, the four TLS cache calls, DumpAllocatorStats
};
static const struct { const char *build, *what; int layout; uint64_t obj, vtable, cut; uint32_t cut_insn; } k_ue[] = {
    { "feae83dc9e9fb34c77d0a62f1fa9ae9f", "Batman: Arkham Knight 1.0.5", UE3, 0x51818c0, 0x329a408, 0x192ec14, 0x140004a4 },
    // Octopath Traveler 0 1.0.5: the FMallocBinned3 object (main+0x68022c8, bss), its vtable (main+0x5b06f38, 26 slots), the cut constructor call (main+0x12e40, a nop after the rewrite)
    { "9fe60a212cff9b9a3656ab63d4f882e5", "Octopath Traveler 0 1.0.5", UE5, 0x68022c8, 0x5b06f38, 0x12e40, 0xd503201f },
    // Octopath Traveler 0 1.0.5 (Chinese release): the same game as the row above, its own main build with the engine's data 0x3000 bytes higher: the FMallocBinned3 object (main+0x68052c8, bss), its vtable (main+0x5b09f38, 26 slots), the cut constructor call (main+0x12e40, a nop after the rewrite)
    { "e3e401c28d9fd3b1f9e033bb7bb31d42", "Octopath Traveler 0 1.0.5 (Chinese)", UE5, 0x68052c8, 0x5b09f38, 0x12e40, 0xd503201f },
    // DRAGON QUEST VII Reimagined 1.2.0: no fixed object (0: made by GCreateMalloc, given at the gate), its vtable (main+0x5e4c0e8, 21 slots), the cut constructor call (main+0x32758dc)
    { "f7ec03e4cb9de3bd8319d4e899d2e9cc", "DRAGON QUEST VII Reimagined 1.2.0", UE4_27, 0, 0x5e4c0e8, 0x32758dc, 0xd503201f },
    // Sparking! ZERO base 1.0.0: build-specific allocator evidence from the imported ue_malloc.tsv.
    { "764daf48e0d3500e369c1baffa5159d6", "DRAGON BALL: Sparking! ZERO 1.0.0", UE4_27, 0, 0x8624128, 0x1db9b10, 0xd503201f },
    // FINAL FANTASY RESONANCE 1.0.1: the FMallocBinned3 object (main+0x77c6210, bss), its vtable (main+0x67df800, 32 slots), the cut constructor call (main+0x137f0)
    { "84e182f72ee1da4f477804bd05b54c15", "FINAL FANTASY RESONANCE 1.0.1", UE5_6, 0x77c6210, 0x67df800, 0x137f0, 0xd503201f },
    // FINAL FANTASY RESONANCE 1.0.1 (Asian release): the same engine and the same addresses as the row above, in its own main build: the FMallocBinned3 object (main+0x77c6210, bss), its vtable (main+0x67df800, 32 slots), the cut constructor call (main+0x137f0)
    { "b7f965b9d7227db8e29f04e84ea7331b", "FINAL FANTASY RESONANCE 1.0.1 (Asian)", UE5_6, 0x77c6210, 0x67df800, 0x137f0, 0xd503201f },
};
enum { NSLOT = 32 };

static malloc_zone_t *g_zone;
static _Atomic int64_t g_used, g_peak;   // bytes in use (usable sizes) and their high-water mark, for the [mem] line (one per 256 MB of new peak)
static void used(int64_t d) {
    int64_t after = atomic_fetch_add(&g_used, d) + d, peak = atomic_load(&g_peak);
    while (after > peak && !atomic_compare_exchange_weak(&g_peak, &peak, after)) {}
    if (after > peak && after >> 28 != peak >> 28) LOG("[mem] Unreal heap (host malloc zone) up to %.2f GB in use", after / 1073741824.0);
}
static void *alloc(size_t n, uint32_t a) {
    size_t alignment = ue_malloc_alignment(n, a);
    if (!alignment) return NULL;
    void *p = alignment == 16 ? malloc_zone_malloc(g_zone, n ? n : 1) : malloc_zone_memalign(g_zone, alignment, n ? n : 1);
    if (p) used((int64_t)malloc_size(p));
    return p;
}
// Vengeance 1.0.3 relies on Binned3 retaining recently freed map nodes
// until reuse. Keep the compatibility behavior local to that known main.
// Each thread retains at most 512 KiB; all threads share an 8 MiB hard cap.
enum { UE_RETIRE_BUDGET = 8 * 1024 * 1024 };
static bool g_retain_small;
static _Atomic size_t g_retained;
static pthread_once_t g_retire_once = PTHREAD_ONCE_INIT;
static pthread_key_t g_retire_key;
static bool g_retire_ready;
static void retire_dispose(void *p) { malloc_zone_free(g_zone, p); }
static void retire_destroy(void *arg) {
    ue_retire_drain(arg, &g_retained, retire_dispose);
    free(arg);
}
static void retire_init(void) { g_retire_ready = pthread_key_create(&g_retire_key, retire_destroy) == 0; }
static ue_retire_ring *retire_get(bool create) {
    if (!g_retain_small) return NULL;
    pthread_once(&g_retire_once, retire_init);
    if (!g_retire_ready) return NULL;
    ue_retire_ring *r = pthread_getspecific(g_retire_key);
    if (!r && create) {
        r = calloc(1, sizeof *r);
        if (r && pthread_setspecific(g_retire_key, r)) { free(r); r = NULL; }
    }
    return r;
}
static void retire_drain_current(void) {
    ue_retire_drain(retire_get(false), &g_retained, retire_dispose);
}
static void release(void *p) {
    if (!p) return;
    ue_retire_ring *r = retire_get(false);
    if (ue_retire_contains(r, p)) die("Unreal heap: duplicate release in thread-local freed ring");
    size_t n = malloc_size(p);
    used(-(int64_t)n);
    if (n <= UE_RETIRE_MAX && ue_retire_offer(r ? r : retire_get(true), &g_retained,
                                             UE_RETIRE_BUDGET, p, n, retire_dispose)) return;
    retire_dispose(p);
}
static void *realloc_aligned(void *p, size_t n, uint32_t a) {
    if (!p) return alloc(n, a);
    if (!n) { release(p); return NULL; }
    size_t old = malloc_size(p), alignment = ue_malloc_alignment(n, a);
    if (!alignment) return NULL;
    if (alignment == 16 && !(g_retain_small && old <= UE_RETIRE_MAX)) { void *q = malloc_zone_realloc(g_zone, p, n); if (q) used((int64_t)malloc_size(q) - (int64_t)old); return q; }
    int fits = !((uintptr_t)p & (alignment - 1)) && old >= n;
    if (fits && (n > old / 2 || malloc_good_size(n) >= old)) return p;
    // Allocate before releasing the original. Failure never loses the caller's block.
    void *q = alloc(n, a); if (!q) return fits ? p : NULL;
    memcpy(q, p, old < n ? old : n); release(p); return q;
}

static void *m_Malloc(void *self, size_t n, uint32_t a) {
    (void)self; void *p = alloc(n, a);
    if (!p) die("Unreal heap: out of memory (%zu bytes, alignment %u, %.2f GB in use)", n, a, atomic_load(&g_used) / 1073741824.0);
    return p;
}
static void *m_TryMalloc(void *self, size_t n, uint32_t a) { (void)self; return alloc(n, a); }
static void *m_Realloc(void *self, void *p, size_t n, uint32_t a) {
    (void)self; void *q = realloc_aligned(p, n, a);
    if (!q && n) die("Unreal heap: out of memory in Realloc (%zu bytes, alignment %u, %.2f GB in use)", n, a, atomic_load(&g_used) / 1073741824.0);
    return q;
}
static void *m_TryRealloc(void *self, void *p, size_t n, uint32_t a) { (void)self; return realloc_aligned(p, n, a); }
static void m_Free(void *self, void *p) { (void)self; release(p); }
static size_t m_QuantizeSize(void *self, size_t n, uint32_t a) { (void)self; (void)a; return malloc_good_size(n); }
static bool m_GetAllocationSize(void *self, void *p, size_t *out) { (void)self; if (!p) return false; *out = malloc_size(p); return true; }
static void *m_Malloc32(void *self, uint32_t n, uint32_t a) { return m_Malloc(self, n, a); }
static void *m_Realloc32(void *self, void *p, uint32_t n, uint32_t a) { return m_Realloc(self, p, n, a); }
static uint32_t m_QuantizeSize32(void *self, uint32_t n, uint32_t a) { size_t q = m_QuantizeSize(self, n, a); return q > UINT32_MAX ? n : (uint32_t)q; }
static bool m_GetAllocationSize32(void *self, void *p, uint32_t *out) { (void)self; if (!p || !out) return false; size_t n = malloc_size(p); if (n > UINT32_MAX) return false; *out = (uint32_t)n; return true; }
static void m_Trim(void *self) { (void)self; retire_drain_current(); }
static void m_Nothing(void *self) { (void)self; }
static void *noop_for_layout(int L, int slot) {
    // These are the Trim and ClearAndDisableTLSCaches slots from upstream.
    static const int drain[][2] = {
        [UE3] = {13, 22}, [UE4_24] = {8, 10}, [UE4_27] = {10, 12},
        [UE5] = {13, 15}, [UE5_6] = {15, 19},
    };
    return (slot == drain[L][0] || slot == drain[L][1]) ? (void *)m_Trim : (void *)m_Nothing;
}   // Trim (its bool argument is ignored), the thread-local cache setup and teardown, DumpAllocatorStats
static void *g_legacy_vt[NSLOT + 2];
#define g_vt (g_legacy_vt + 2)
static const char *g_what;

// Observation gate OBS_UE_MALLOC: the allocator object GCreateMalloc just made (x19), before anything calls it
static void obj_made(const uint64_t *regs) {
    *(void **)(uintptr_t)regs[19] = g_vt;
    static int once; if (!once++) LOG("%s: Unreal's allocator (FMallocBinned3, made at run time at %#llx) runs on a host malloc zone", g_what, (unsigned long long)regs[19]);
}

// Automatic constructor gates have a separate ABI from the legacy x19 path.
static void *g_auto_vt[NSLOT + 2];
static void auto_obj_made(const uint64_t *regs) {
    if (!regs[0] || regs[0] % sizeof(void *)) die("Unreal automatic allocator: invalid constructor object");
    *(void **)(uintptr_t)regs[0] = g_auto_vt + 2;
}
static void install_auto(module_t *m) {
    int L;
    switch (m->ue_malloc_slot) {
        case 17: L = UE4_24; break;
        case 19: L = UE4_27; break;
        case 22: L = UE5; break;
        case 26: L = UE5_6; break;
        default: die("Unreal automatic allocator: unknown layout %llu", (unsigned long long)m->ue_malloc_slot); return;
    }
    uint64_t vt = m->ue_malloc_vt, end = m->key_page_off;
    size_t bytes = sizeof(void *) * k_lay[L].nslot;
    if (vt < m->data_off || vt - m->data_off < 16 || vt % sizeof(void *) ||
        end > m->size || vt > end || bytes > end - vt ||
        !gate_obs_present(OBS_UE_MALLOC_AUTO) || gate_obs_present(OBS_UE_MALLOC))
        die("Unreal automatic allocator: invalid fixups or missing/conflicting gate");
    memcpy(g_auto_vt, m->base + vt - 16, bytes + 16); // retain offset-to-top and RTTI
    void **v = g_auto_vt + 2;
    v[k_lay[L].malloc_] = (void *)m_Malloc; v[k_lay[L].realloc_] = (void *)m_Realloc;
    if (k_lay[L].try_malloc) v[k_lay[L].try_malloc] = (void *)m_TryMalloc;
    if (k_lay[L].try_realloc) v[k_lay[L].try_realloc] = (void *)m_TryRealloc;
    v[k_lay[L].free_] = (void *)m_Free; v[k_lay[L].quantize] = (void *)m_QuantizeSize;
    v[k_lay[L].get_size] = (void *)m_GetAllocationSize;
    for (int n = 0; n < 6 && k_lay[L].nothing[n]; n++) v[k_lay[L].nothing[n]] = noop_for_layout(L, k_lay[L].nothing[n]);
    g_zone = malloc_create_zone(0, 0);
    if (!g_zone) die("Unreal automatic allocator: cannot create zone");
    malloc_set_zone_name(g_zone, "guest Unreal heap");
    g_retain_small = !strcmp(m->build_id, "0a4f14a5c12f470a4d3168a8f2ae6005");
    if (g_retain_small) LOG("Unreal heap: bounded small-block retention enabled (512 KiB/thread, 8 MiB total)");
    gate_obs_set(OBS_UE_MALLOC_AUTO, auto_obj_made);
    LOG("Unreal automatic allocator: installed layout %llu at main+%#llx",
        (unsigned long long)m->ue_malloc_slot, (unsigned long long)vt);
}

// Called once the modules are loaded and relocated, before any guest code runs
void dm_ue_malloc_install(void) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
        module_t *m = &g_mod[i];
        if (m->ue_malloc_vt || m->ue_malloc_slot || gate_obs_present(OBS_UE_MALLOC_AUTO)) {
            for (int k = 0; k < (int)(sizeof k_ue / sizeof k_ue[0]); k++)
                if (!strcmp(m->build_id, k_ue[k].build)) die("Unreal automatic allocator conflicts with registered build");
            install_auto(m); return;
        }
    }
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main"))
        for (int k = 0; k < (int)(sizeof k_ue / sizeof k_ue[0]); k++) if (!strcmp(g_mod[i].build_id, k_ue[k].build)) {
            module_t *m = &g_mod[i]; uint8_t *b = m->base; int L = k_ue[k].layout;
            uint64_t vt = k_ue[k].vtable, obj = k_ue[k].obj, cut = k_ue[k].cut, end = m->key_page_off;
            size_t bytes = sizeof(void *) * k_lay[L].nslot;
            if (cut > m->text_end || m->text_end - cut < 4 || cut & 3 ||
                vt < m->data_off || vt - m->data_off < 16 || (vt & 7) ||
                end > m->size || vt > end || bytes > end - vt ||
                (obj && (obj < m->data_off || (obj & 7) || obj > end || end - obj < sizeof(void *))))
                die("%s: invalid registered allocator layout", k_ue[k].what);
            if (*(uint32_t *)(b + cut) != k_ue[k].cut_insn) { LOG("[RED] %s: main is rewritten without the allocator cut (its patches.py): guest allocator runs", k_ue[k].what); return; }
            if (!k_ue[k].obj && !gate_obs_present(OBS_UE_MALLOC)) { LOG("[RED] %s: main is rewritten without the allocator gate (OBS of its patches.py): the allocator would have no vtable", k_ue[k].what); return; }
            memcpy(g_legacy_vt, b + vt - 16, bytes + 16); // retain Itanium header and original trivial slots
            g_vt[k_lay[L].malloc_] = L == UE3 ? (void *)m_Malloc32 : (void *)m_Malloc;
            g_vt[k_lay[L].realloc_] = L == UE3 ? (void *)m_Realloc32 : (void *)m_Realloc;
            if (k_lay[L].try_malloc) g_vt[k_lay[L].try_malloc] = (void *)m_TryMalloc;
            if (k_lay[L].try_realloc) g_vt[k_lay[L].try_realloc] = (void *)m_TryRealloc;
            g_vt[k_lay[L].free_] = (void *)m_Free;
            g_vt[k_lay[L].quantize] = L == UE3 ? (void *)m_QuantizeSize32 : (void *)m_QuantizeSize;
            g_vt[k_lay[L].get_size] = L == UE3 ? (void *)m_GetAllocationSize32 : (void *)m_GetAllocationSize;
            for (int s = 0; s < 6 && k_lay[L].nothing[s]; s++) g_vt[k_lay[L].nothing[s]] = noop_for_layout(L, k_lay[L].nothing[s]);
            g_zone = malloc_create_zone(0, 0); if (!g_zone) die("Unreal: cannot create allocator zone"); malloc_set_zone_name(g_zone, "guest Unreal heap"); g_what = k_ue[k].what;
            if (!k_ue[k].obj) { gate_obs_set(OBS_UE_MALLOC, obj_made); continue; }
            *(void **)(b + k_ue[k].obj) = g_vt;
            LOG("%s: Unreal's allocator (FMallocBinned3 at main+%#llx) runs on a host malloc zone", k_ue[k].what, (unsigned long long)k_ue[k].obj);
        }
}
