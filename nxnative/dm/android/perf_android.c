// Android port: display rate and CPU performance hints for the presents (gfx_vk_present.c calls dm_perf_frame before each present).
// - Display rate: Android's FIFO swapchain follows the display, which on many devices runs at 90, 120 or 144 Hz; the NVN layer paces
//   presents to the game's period (hle_nvn.c acquire), and the window asks the display for a rate that period divides (dm_perf_window).
// - ADPF (APerformanceHint, Android 13): the presenting thread reports how long each frame's work took against the frame period, so the
//   CPU governor raises clocks before a frame runs late instead of after (the hint is ignored where the API is missing).
#include <android/native_window.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/syscall.h>
#include <sched.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include "dm.h"
#include "gfx_vk_source_continuity.h"
#include "gfx_vk_perf_work.h"
#include "gfx_vk_adpf_source.h"
#include "gfx_vk_adpf_threads.h"
#include "gfx_vk_adpf_scan.h"
#include "gfx_vk_turbo_need.h"
#include "gfx_vk_replay_need.h"
#include "gfx_vk_perf_vendor.h"

// Headless and legacy player fronts retain gap-based continuity.
__attribute__((weak)) uint64_t dm_front_lifecycle_epoch(void) { return 0; }

typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
typedef struct AWorkDuration AWorkDuration;
static struct {
    APerformanceHintManager *(*get)(void);
    APerformanceHintSession *(*create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    int (*update)(APerformanceHintSession *, int64_t);
    int (*report)(APerformanceHintSession *, int64_t);
    int (*set_threads)(APerformanceHintSession *, const int32_t *, size_t);
    // Android 15: the frame's GPU time beside its CPU time (the GPU's clock follows it too)
    int (*report2)(APerformanceHintSession *, AWorkDuration *);
    AWorkDuration *(*wd_create)(void);
    void (*wd_start)(AWorkDuration *, int64_t); void (*wd_total)(AWorkDuration *, int64_t); void (*wd_cpu)(AWorkDuration *, int64_t); void (*wd_gpu)(AWorkDuration *, int64_t);
    // Android 16: a load that rises now, for the clocks to follow at once rather than over the next frames
    int (*increase)(APerformanceHintSession *, bool cpu, bool gpu, const char *name);
} H;
static APerformanceHintSession *g_hint; static int64_t g_hint_target; static int32_t g_hint_tids[8]; static int g_hint_n;
// Session configuration revision: both accepted target and membership changes
// invalidate pending source samples, even if a later configuration matches.
static uint64_t g_hint_thread_revision;
// Worker-owned publication; the hint session itself remains replay-owned.
static _Atomic int32_t g_hint_critical[DM_ADPF_WORKER_COUNT];
static int32_t g_hint_producer;
static uint64_t g_hint_producer_epoch;
void dm_perf_critical_thread(unsigned role, int active) {
    if (role>=DM_ADPF_WORKER_COUNT) return;
    int32_t tid=(int32_t)gettid();
    if (active) atomic_store_explicit(&g_hint_critical[role],tid,memory_order_release);
    else atomic_compare_exchange_strong_explicit(&g_hint_critical[role],&tid,0,
        memory_order_acq_rel,memory_order_relaxed);
}
static int hint_critical_pick(int32_t self,int32_t pick[DM_ADPF_MAX_THREADS]) {
    int32_t roles[DM_ADPF_WORKER_COUNT];
    for (unsigned i=0;i<DM_ADPF_WORKER_COUNT;++i)
        roles[i]=atomic_load_explicit(&g_hint_critical[i],memory_order_acquire);
    return dm_adpf_merge_tasks(self,g_hint_producer,roles,DM_ADPF_WORKER_COUNT,NULL,0,pick);
}
static AWorkDuration *g_wd;   // made once, its fields set for each frame's report

static int64_t perf_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; }
static int64_t perf_thread_cpu(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts))return -1;
    return (int64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}

static _Atomic uint32_t g_perf_gpu_vendor;
void dm_perf_gpu_vendor(uint32_t vendor) {
    atomic_store_explicit(&g_perf_gpu_vendor,vendor,memory_order_release);
    if (vendor==0x144d)
        LOG("[perf] Samsung Vulkan: native Android performance hints; automatic prime-only replay pinning disabled");
}
static _Atomic int g_thermal_boost_blocked;

// The pressure worker is the only writer. Keep reporting actual work to
// Android, while withholding optional workload-increase notifications during
// severe throttling and until the device has stayed at Light or below.
void dm_perf_thermal_sample(int status, int64_t now_ns) {
    // Android's AThermalStatus values. The platform APIs are loaded by
    // gfx_vk_core.c without requiring the NDK thermal header in C builds.
    enum { THERMAL_LIGHT = 1, THERMAL_SEVERE = 3 };
    static int64_t cool_since_ns;
    if (status >= THERMAL_SEVERE)
        atomic_store_explicit(&g_thermal_boost_blocked, 1, memory_order_relaxed);
    if (status < 0 || status > THERMAL_LIGHT) {
        cool_since_ns = 0;
        return;
    }
    if (!cool_since_ns) cool_since_ns = now_ns;
    if (now_ns - cool_since_ns >= INT64_C(6000000000))
        atomic_store_explicit(&g_thermal_boost_blocked, 0, memory_order_relaxed);
}

static int thermal_boost_allowed(void) {
    return !atomic_load_explicit(&g_thermal_boost_blocked, memory_order_relaxed);
}

// DM_GPU_TURBO=1 (live, read every 60 presents): Adreno's GPU at its highest clock (thermal limits still apply) through the KGSL property libadrenotools'
// adrenotools_set_turbo sets: power control off on /dev/kgsl-3d0; 0 gives it back. A frame held at 30 fps lets the GPU governor lower the clock until the work
// fills the frame, so its GPU time says little about what 60 would need. Any Vulkan driver on KGSL (Qualcomm's, Turnip)
// DM_GPU_TURBO=auto: on while frames miss the display, off again when the GPU has little to do. Measured on a Galaxy Z Fold7 (Adreno 830, Super Mario Bros.
// Wonder, no ADPF, rate held at 60): the governor gave 222-443 MHz, enough for the world map (11-16 of 300 frames dropped) but not for a course (31-115 of 300,
// GPU 12-19 ms a frame); at the highest clock the course dropped 3-5 of 300. On: 4 or more of the last 64 frames late on screen. Off: at least the hold since
// it went on, no frame late, and the GPU's mean frame time under AUTO_OFF_NS at the highest clock (a third of the period: room at a clock 3.5x lower). Turning
// on again within 30 s of turning off doubles the hold (20 s to 5 min), so a scene at the edge does not swing
#define AUTO_OFF_NS 3500000ll
static int64_t g_gpu_mean;   // the GPU's frame time, a running mean over ~16 frames (dm_perf_frame_cost)
static int shown_late(void);
static int turbo_auto(int on) {
    static int64_t since, off_at, hold = 20000000000ll; int64_t now = perf_now(); int late = shown_late();
    if (!on) {
        if (late < 4) return 0;
        if (off_at && now - off_at < 30000000000ll) hold = hold * 2 > 300000000000ll ? 300000000000ll : hold * 2;
        since = now; LOG("[perf] DM_GPU_TURBO=auto: on (%d of 64 frames late, GPU %.1f ms; held at least %.0f s)", late, g_gpu_mean / 1e6, hold / 1e9); return 1;
    }
    if (now - since < hold || late > 0 || g_gpu_mean <= 0 || g_gpu_mean >= AUTO_OFF_NS) return 1;
    off_at = now; LOG("[perf] DM_GPU_TURBO=auto: off (GPU %.1f ms at the highest clock)", g_gpu_mean / 1e6); return 0;
}
// The KGSL property is device-wide and outlives the app, so the power control goes back to the governor when the app pauses or ends (front_android.c
// on_pause, on_destroy, host_thread when the game ends itself); the next presents set it again. A device without KGSL (Mali, Xclipse) or one that refuses the ioctl is tried once and then left alone.
static pthread_mutex_t g_turbo_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_turbo_on, g_turbo_dead;   // what was last set; the property could not be set
static dm_turbo_need_state g_turbo_need;
static int g_turbo_need_mode;
static int turbo_frame_held(void);
static int turbo_set(int want) {
    struct { unsigned type; void *value; size_t size; } prop; uint32_t enable = !want;   // (kgsl.h kgsl_device_getproperty; KGSL_PROP_PWRCTRL 0xE: 0 = power control off)
    prop.type = 0xE; prop.value = &enable; prop.size = sizeof enable;
    int fd = open("/dev/kgsl-3d0", O_RDWR); int r = fd < 0 ? -1 : ioctl(fd, _IOW(0x09, 0x32, prop), &prop);   // IOCTL_KGSL_SETPROPERTY
    int err = errno;
    if (fd >= 0) close(fd);
    errno = err; return r;
}
static void gpu_turbo(void) {
    if (!dm_perf_vendor_kgsl(atomic_load_explicit(&g_perf_gpu_vendor,memory_order_acquire))) return;
    pthread_mutex_lock(&g_turbo_mu);
    if (g_turbo_dead) { pthread_mutex_unlock(&g_turbo_mu); return; }
    const char *e = getenv("DM_GPU_TURBO");
    int need = e && !strcmp(e, "need");
    int automatic = e && !strcmp(e, "auto");
    if (need != g_turbo_need_mode) {
        memset(&g_turbo_need, 0, sizeof g_turbo_need);
        if (need && g_turbo_on) g_turbo_need.since = perf_now();
        g_turbo_need_mode = need;
    }
    // Upstream #516: a held source frame can be on time at the longer
    // interval, so late-display observations alone cannot request recovery.
    int thermal_limited = (need || automatic) && !thermal_boost_allowed();
    int want = 0;
    if (!thermal_limited) {
        if (need) want = dm_turbo_need_step(&g_turbo_need, g_turbo_on, perf_now(),
                                           shown_late(), turbo_frame_held(), g_gpu_mean);
        else if (automatic) want = turbo_auto(g_turbo_on);
        else want = e && atoi(e) > 0;
    }
    if (want != g_turbo_on) {
        static int release_failed;
        if (turbo_set(want)) {
            if (want) {
                g_turbo_dead = 1;
                LOG("[RED] [perf] DM_GPU_TURBO=%s: turbo unavailable (%s)", e, strerror(errno));
            } else if (!release_failed) {
                release_failed = 1;
                LOG("[RED] [perf] DM_GPU_TURBO: restoring GPU governor failed (%s); retrying", strerror(errno));
            }
        } else {
            release_failed = 0;
            if (thermal_limited) g_turbo_need.off_at = 0;
            g_turbo_on = want; LOG("[perf] DM_GPU_TURBO=%d: %s", want, want ? "the GPU at its highest clock (power control off)" : "the GPU's own clock control again");
        }
    }
    pthread_mutex_unlock(&g_turbo_mu);
}
void dm_perf_gpu_release(void) {
    pthread_mutex_lock(&g_turbo_mu);
    if (g_turbo_on && !turbo_set(0)) { g_turbo_on = 0; LOG("[perf] DM_GPU_TURBO: the GPU's own clock control again (the app paused or ended)"); }
    if (!g_turbo_on) { memset(&g_turbo_need, 0, sizeof g_turbo_need); g_turbo_need_mode = 0; }
    pthread_mutex_unlock(&g_turbo_mu);
}

static void hint_init(int64_t target) {
    static int tried, available;
    static unsigned failures;
    static int64_t retry_at;
    if (g_hint) return;
    if (!tried) {
        tried = 1;
        gpu_turbo();
        if (getenv("DM_NO_ADPF")) return;
        void *lib = dlopen("libandroid.so", RTLD_NOW); if (!lib) return;
        H.get = dlsym(lib, "APerformanceHint_getManager"); H.create = dlsym(lib, "APerformanceHint_createSession");
        H.update = dlsym(lib, "APerformanceHint_updateTargetWorkDuration"); H.report = dlsym(lib, "APerformanceHint_reportActualWorkDuration");
        H.set_threads = dlsym(lib, "APerformanceHint_setThreads");   // Android 14
        H.report2 = dlsym(lib, "APerformanceHint_reportActualWorkDuration2");   // Android 15
        H.wd_create = dlsym(lib, "AWorkDuration_create");
        H.wd_start = dlsym(lib, "AWorkDuration_setWorkPeriodStartTimestampNanos"); H.wd_total = dlsym(lib, "AWorkDuration_setActualTotalDurationNanos");
        H.wd_cpu = dlsym(lib, "AWorkDuration_setActualCpuDurationNanos"); H.wd_gpu = dlsym(lib, "AWorkDuration_setActualGpuDurationNanos");
        if (!H.wd_create || !H.wd_start || !H.wd_total || !H.wd_cpu || !H.wd_gpu || !(H.report2 && (g_wd = H.wd_create()))) H.report2 = NULL;
        H.increase = dlsym(lib, "APerformanceHint_notifyWorkloadIncrease");   // Android 16
        if (!H.get || !H.create || !H.report) { LOG("[perf] no APerformanceHint on this Android: CPU hints off"); return; }
        available = 1;
    }
    if (!available) return;
    int64_t now = perf_now();
    if (now < retry_at) return;
    APerformanceHintManager *m = H.get();
    if (m) {
        int32_t tid = (int32_t)gettid();
        int32_t pick[DM_ADPF_MAX_THREADS];
        int npick=hint_critical_pick(tid,pick);
        g_hint = H.create(m, pick, (size_t)npick, target);
        // Android 13 can create a multi-TID session but lacks setThreads.
        // If a startup TID races worker exit, preserve the owner-only path.
        if (!g_hint && npick>1) {
            npick=1;
            g_hint=H.create(m,&tid,1,target);
        }
        if (g_hint) {
            memcpy(g_hint_tids,pick,(size_t)npick*sizeof pick[0]);
            g_hint_n=npick; g_hint_target = target;
            LOG("[perf] ADPF session open (target %.2f ms, thread %d; GPU time %s, load increases %s)", target / 1e6, tid,
                H.report2 ? "reported" : "not reported", H.increase ? "signalled" : "not signalled");
            return;
        }
    }
    // A transient service/session refusal must not disable hints for the
    // rest of gameplay. Retry at 1, 2, 4, 8, 16, then 32 second intervals.
    retry_at = now + (INT64_C(1000000000) << failures);
    if (failures < 5) ++failures;
    if (failures == 1) LOG("[perf] ADPF session unavailable; bounded retry enabled");
}
// The other threads that do frame work: the presenting thread is the game's render thread, and its main thread (the simulation) and job workers set
// the pace as much. Every 300 frames the threads that used at least 15% of a core since the last look join the session (up to 5 besides the
// presenting one), the ones that went idle leave it. Without them NEO's main thread ran on mid cores at 1.9 of 3.5 GHz and its bursts made
// 45 to 80 ms frames. Needs APerformanceHint_setThreads (Android 14)
static int task_ticks(int tid, uint64_t *ticks) {
    char p[64], b[512]; snprintf(p, sizeof p, "/proc/self/task/%d/stat", tid);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f); int ok = !ferror(f); fclose(f); b[n] = 0;
    char *c = strrchr(b, ')'); if (!ok || !c) return 0;
    uint64_t ut = 0, st = 0; int field = 2;
    for (char *t = c + 1; *t && field < 15; t++) if (*t == ' ') {
        ++field;
        if (field == 14 || field == 15) {
            char *end;
            if (t[1] < '0' || t[1] > '9') return 0;
            errno = 0;
            uint64_t value = strtoull(t + 1, &end, 10);
            if (errno || (*end != ' ' && *end != '\n')) return 0;
            if (field == 14) ut = value; else st = value;
        }
    }
    if (field != 15 || st > UINT64_MAX - ut) return 0;
    *ticks = ut + st;
    return 1;
}
static dm_adpf_scan_mailbox g_adpf_scan=DM_ADPF_SCAN_INIT;
static int hint_task_snapshot(dm_adpf_scan_sample *s,uint64_t epoch) {
    if (epoch&1u) return 0;
    DIR *d=opendir("/proc/self/task");
    if (!d) return 0;
    s->count=0;
    struct dirent *e;uint64_t ticks;
    while ((e=readdir(d)) && s->count<DM_ADPF_SCAN_TASKS) {
        int tid=atoi(e->d_name);
        if (tid > 0 && task_ticks(tid, &ticks))
            s->rows[s->count++]=(dm_adpf_task){tid,ticks};
    }
    closedir(d);
    s->at=perf_now();s->epoch=epoch;
    return s->count && dm_lifecycle_source_current(epoch,dm_front_lifecycle_epoch());
}
// The existing pressure worker services one coalesced request at a time.
// Never hold the mailbox lock while walking procfs.
void dm_perf_task_sample(void) {
    dm_adpf_scan_online(&g_adpf_scan);
    if (!dm_adpf_scan_claim(&g_adpf_scan)) return;
    dm_adpf_scan_sample s;
    if (hint_task_snapshot(&s,dm_front_lifecycle_epoch())) dm_adpf_scan_publish(&g_adpf_scan,&s);
}

// A utilization sample may outlive its thread. Prune such entries only
// on a rejected membership update, without polling owned worker roles.
static void hint_prune_sampled(int32_t *sampled,int nsampled,const int32_t *critical,int ncritical) {
    for (int i=0;i<nsampled;++i) {
        if (sampled[i]<=0) continue;
        int owned=0;
        for (int j=0;j<ncritical;++j) owned|=sampled[i]==critical[j];
        uint64_t ticks;
        if (!owned && !task_ticks(sampled[i],&ticks)) sampled[i]=0;
    }
}
static void hint_threads_scan(int32_t self) {
    if (!g_hint || !H.set_threads) return; // no /proc scan when hints cannot use it
    static dm_adpf_task prev[DM_ADPF_SCAN_TASKS]; static int np; static int64_t last;
    static int32_t sampled[DM_ADPF_MAX_THREADS], prior[DM_ADPF_MAX_THREADS];
    static int nsampled, nprior;
    static int64_t retry_at;
    static unsigned frames;
    static uint64_t scan_epoch=UINT64_MAX;
    int64_t now = perf_now();
    uint64_t epoch=dm_front_lifecycle_epoch();
    if (scan_epoch!=epoch) {
        scan_epoch=epoch;np=nsampled=0;last=0;frames=0;
    }
    dm_adpf_scan_sample sample;
    int have=dm_adpf_scan_take(&g_adpf_scan,&sample);
    if (frames++ % 300 == 0) {
        uint64_t ticks;
        if (g_hint_producer && !task_ticks(g_hint_producer,&ticks)) g_hint_producer=0;
        // Legacy frontends and a failed pressure-worker startup retain
        // the original synchronous sampling path.
        if (!dm_adpf_scan_request(&g_adpf_scan))
            have=hint_task_snapshot(&sample,epoch);
    }
    if (have && sample.epoch==epoch && sample.at>last) {
        double secs=last?(sample.at-last)/1e9:0;
        int nc=sample.count;dm_adpf_task *cur=sample.rows;
        nsampled=0;
        if (secs>0) {
            long hz=sysconf(_SC_CLK_TCK);
            double need = 0.15 * secs * (double)(hz > 0 ? hz : 100);
            nsampled = dm_adpf_pick_tasks(prev, np, cur, nc, self, need, sampled);
        }
        memcpy(prev,cur,(size_t)nc*sizeof *prev);np=nc;last=sample.at;
    }
    int32_t critical[DM_ADPF_MAX_THREADS],pick[DM_ADPF_MAX_THREADS];
    int ncritical=hint_critical_pick(self,critical);
    // A departed critical worker must not survive in the cached utilization
    // list until the next scan. A current role always wins over that cache.
    for (int i=0;i<nprior;++i) {
        int present=0;
        for (int j=0;j<ncritical;++j) present|=prior[i]==critical[j];
        if (!present) for (int j=0;j<nsampled;++j)
            if (sampled[j]==prior[i]) sampled[j]=0;
    }
    memcpy(prior,critical,(size_t)ncritical*sizeof prior[0]); nprior=ncritical;
    int npick=dm_adpf_merge_tasks(self,0,critical,ncritical,sampled,nsampled,pick);
    int same = npick == g_hint_n; for (int i = 0; same && i < npick; i++) { int in = 0; for (int j = 0; j < g_hint_n; j++) in |= g_hint_tids[j] == pick[i]; same = in; }
    if (same) { retry_at=0; return; }
    if (now<retry_at) return;
    if (H.set_threads(g_hint, pick, (size_t)npick)) {
        hint_prune_sampled(sampled,nsampled,critical,ncritical);
        retry_at=now+500000000ll;
        LOG("[perf] ADPF: the session refused threads");
        return;
    }
    retry_at=0;
    memcpy(g_hint_tids, pick, sizeof(int32_t) * (size_t)npick); g_hint_n = npick;
    ++g_hint_thread_revision;
    char l[160]; size_t o = 0; for (int i = 0; i < npick; i++) o += snprintf(l + o, sizeof l - o, " %d", pick[i]);
    LOG("[perf] ADPF session threads:%s", l);
}

// DM_PIN_REPLAY (start-up): the replay thread (DM_NVN_ASYNC, hle_nvn.c replay_main) kept to the fastest cores. prime: the cores of the highest maximum clock
// (a Snapdragon 8+ Gen 1's Cortex-X2), big: every core above the lowest maximum clock. Left to the scheduler, Unicorn Overlord's battle map replay took
// 13 to 20 ms a frame from run to run with the same ~3,500 draws.
// The replay thread calls this at its start and again before each present. A Galaxy S25 Ultra (Snapdragon 8 Elite, prime cores 6 and 7) refused it at the
// start of 3 of about 30 runs of Breath of the Wild, and those runs stayed slower; all eight cores were online and allowed to the app when read during a run,
// so the refusal seems to come while the app is still being moved into its foreground core group (a guess, not seen directly). So a refusal is tried again,
// every 120 presents for up to 60 tries, and the log says which try held
// Demand policy uses real NVN source replay cost, never generated frames.
// Save the thread's actual affinity before narrowing it; unlike the donor,
// restore that mask, not every configured CPU (Android cpusets can restrict it).
static _Atomic int64_t g_replay_mean;
static void replay_need(void) {
    static _Thread_local dm_replay_need_state policy;
    static _Thread_local cpu_set_t original;
    static _Thread_local unsigned calls, refused;
    if (++calls % 60) return;
    int64_t mean = atomic_load_explicit(&g_replay_mean, memory_order_relaxed);
    int thermal_limited = !thermal_boost_allowed();
    int action = thermal_limited ? -policy.pinned : dm_replay_need_step(&policy, perf_now(), mean);
    if (!action) return;
    cpu_set_t target;
    if (action > 0) {
        if (sched_getaffinity(0, sizeof original, &original)) return;
        CPU_ZERO(&target);
        long n = sysconf(_SC_NPROCESSORS_CONF), top = 0, low = 0;
        if (n <= 0 || n > CPU_SETSIZE) return;
        long clocks[CPU_SETSIZE] = {0};
        for (long c = 0; c < n; ++c) if (CPU_ISSET(c, &original)) {
            char path[96]; snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", c);
            FILE *f = fopen(path, "r");
            if (!f) return;
            int ok = fscanf(f, "%ld", &clocks[c]); fclose(f);
            if (ok != 1 || clocks[c] <= 0) return;
            if (clocks[c] > top) top = clocks[c];
            if (!low || clocks[c] < low) low = clocks[c];
        }
        if (!top || top == low) return;
        for (long c = 0; c < n; ++c)
            if (CPU_ISSET(c, &original) && clocks[c] == top) CPU_SET(c, &target);
    } else target = original;
    if (sched_setaffinity(0, sizeof target, &target)) {
        if (!(refused++ % 60)) LOG("[perf] DM_PIN_REPLAY=need: affinity change refused (%s)", strerror(errno));
        return;
    }
    dm_replay_need_commit(&policy, action);
    if (thermal_limited) policy.off_at = 0;
    refused = 0;
    LOG("[perf] DM_PIN_REPLAY=need: %s (source replay mean %.1f ms)", action > 0 ? "prime cores" : "original affinity restored", mean / 1e6);
}
void dm_perf_replay_thread(void) {
    static _Thread_local int need = -1;
    if (need < 0) { const char *e = getenv("DM_PIN_REPLAY"); need = e && !strcmp(e, "need"); }
    if (need) {
        // Device enumeration may follow replay-worker creation. Wait for
        // its identity instead of narrowing the affinity speculatively.
        if (dm_perf_vendor_need_pin(atomic_load_explicit(&g_perf_gpu_vendor,memory_order_acquire))) replay_need();
        return;
    }
    static int state, tries, calls;   // state: 0 not asked yet, 1 settled (pinned, not wanted or given up), 2 refused so far
    if (state == 1 || (state == 2 && ++calls % 120)) return;
    const char *e = getenv("DM_PIN_REPLAY"); if (!e || !*e || !strcmp(e, "0")) { state = 1; return; }
    int prime = !strcmp(e, "prime"); long n = sysconf(_SC_NPROCESSORS_CONF); if (n > 32) n = 32;
    long mhz[32] = {0}, hi = 0, lo = 0;
    for (long c = 0; c < n; c++) { char p[96]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", c); FILE *f = fopen(p, "r");
        if (f) { if (fscanf(f, "%ld", &mhz[c]) != 1) mhz[c] = 0; fclose(f); } mhz[c] /= 1000; if (mhz[c] > hi) hi = mhz[c]; if (mhz[c] && (!lo || mhz[c] < lo)) lo = mhz[c]; }
    if (!hi || hi == lo) { LOG("[perf] DM_PIN_REPLAY: the cores' clocks are unknown or all alike, not pinned"); state = 1; return; }
    cpu_set_t set; CPU_ZERO(&set); char l[96]; size_t o = 0;
    for (long c = 0; c < n; c++) if (prime ? mhz[c] == hi : mhz[c] > lo) { CPU_SET(c, &set); o += snprintf(l + o, sizeof l - o, " %ld", c); }
    if (sched_setaffinity(0, sizeof set, &set)) {
        int err = errno; tries++;
        if (state == 0) { char on[64] = "?"; FILE *f = fopen("/sys/devices/system/cpu/online", "r"); if (f) { if (fgets(on, sizeof on, f)) on[strcspn(on, "\n")] = 0; fclose(f); }
            LOG("[perf] DM_PIN_REPLAY: sched_setaffinity refused CPUs%s (%s; cores online %s): tried again every 120 presents", l, strerror(err), on); }
        state = 2;
        if (tries == 60) { LOG("[perf] DM_PIN_REPLAY: refused %d times (%s), the replay thread is left to the scheduler", tries, strerror(err)); state = 1; }
        return;
    }
    if (tries) LOG("[perf] replay thread on CPUs%s (%s, up to %ld MHz), after %d refusals", l, prime ? "prime" : "big", hi, tries);
    else LOG("[perf] replay thread on CPUs%s (%s, up to %ld MHz)", l, prime ? "prime" : "big", hi);
    state = 1;
}

// ---- adaptive frame rate: when the frames do not fit the period the game asks for, presentation steps to a longer one the display divides evenly
// (60 → 40 → 30 fps; 40 asks the display for 120 Hz), and back when they fit the shorter one with room; a steady rate instead of alternating
// one-vsync and two-vsync frames. DM_ADAPTIVE_FPS=0 keeps the game's own period.
static const int64_t STEPS[] = {16666667, 25000000, 33333333};
__attribute__((weak)) int dm_graphics_target_fps(void) { return 0; }   // 60, 40, 30 fps
static int g_step = 0; static _Atomic int g_adapt = 1; static int64_t g_work_hist[64]; static int g_nwork;
static int64_t g_last_change, g_last_up, g_up_hold = 2000000000; static int g_ok_frames; static uint64_t g_game_period;   // the period the game asks for, before the adaptive step
static int g_nshown;
static _Atomic int g_android_game_mode, g_game_mode_performance;
static _Atomic int g_fps_pin = -1;
// Adapted from shirai91/nx2android 5ead35012b755 (MIT, see NOTICE.md).
// Count only genuine guest 60/30 interval transitions, while a host
// automatic downshift is active. Explicit settings never trigger this.
__attribute__((weak)) uint64_t dm_nvn_interval_changes(void) { return 0; }
typedef struct { uint64_t count; int64_t start; int step, guest_controls; } dm_rate_conflict;
static dm_rate_conflict g_rate_conflict;
static inline void adapt_epoch_reset(void) {
    g_nwork=g_nshown=g_ok_frames=0;
    g_last_change=g_last_up=0;g_up_hold=2000000000ll;
    // Preserve the selected step and established guest controller ownership,
    // but never judge recovery using pre-pause samples or timing windows.
    g_rate_conflict=(dm_rate_conflict){.guest_controls=g_rate_conflict.guest_controls};
}
static inline int dm_rate_conflict_update(dm_rate_conflict *s, int step, int ceiling,
        uint64_t changes, int64_t now) {
    if (s->guest_controls) return 1;
    if (step <= ceiling || s->step != step || !s->start ||
            now < s->start || changes < s->count || now-s->start > 1000000000ll) {
        s->step=step; s->start=now; s->count=changes;
        return 0;
    }
    if (changes-s->count < 6) return 0;
    s->guest_controls=1;
    return 1;
}
void dm_perf_game_mode(int mode) { atomic_store(&g_android_game_mode, mode); }   // main-thread onResume; policy changes stay on the presenting thread
static int adaptive_enabled(void) {
    return atomic_load(&g_adapt) && !atomic_load(&g_game_mode_performance);
}
static void game_mode_sync(void) {   // presenting thread only: publish cached policy to guest acquire without environment reads there
    static unsigned frames; static int explicit_override;
    if (frames++ % 30 == 0) {
        const char *e = getenv("DM_ADAPTIVE_FPS");
        explicit_override = e && *e;
        atomic_store(&g_adapt, !(e && !atoi(e)));
        e = getenv("DM_FPS_PIN"); int v = e ? atoi(e) : 0;
        int pin = v == 60 ? 0 : v == 40 ? 1 : v == 30 ? 2 : -1;
        if (pin != g_fps_pin) { g_fps_pin = pin; LOG("[perf] adaptive frame rate %s", pin < 0 ? "free again" : "pinned"); }
    }
    int want = atomic_load(&g_android_game_mode) == 2 && !explicit_override && g_fps_pin < 0;
    if (want != atomic_load(&g_game_mode_performance)) {
        g_step = 0; g_nwork = g_nshown = g_ok_frames = 0;
        g_last_change = g_last_up = 0; g_up_hold = 2000000000;
        g_rate_conflict=(dm_rate_conflict){0};
        atomic_store(&g_game_mode_performance, want);
        LOG("[perf] Android Game Mode: %s", want ? "performance (game's own period)" : "default pacing policy");
    }
}
// The frame generation's images per game frame (1 = the game alone): the present path's strong one wins (a weak definition, like the display's refresh below)
__attribute__((weak)) int vk_fg_images(void) { return 1; }
// The wait for the present thread is a pace, not work: at 40 or 30 fps it is the longer period's own pace, and with the frame generation on the present thread presents
// more images per game frame, so the game's wait for it is longer by design (or the adaptive rate steps down while the frame generation runs)
int64_t dm_perf_pq_pace(int64_t pq) { return (g_step > 0 || vk_fg_images() > 1) ? pq : 0; }
static int64_t work_pct(int q) {   // the q-th percentile of the last 64 frames' work
    int n = g_nwork < 64 ? g_nwork : 64; if (n < 16) return 0;
    int64_t v[64]; memcpy(v, g_work_hist, sizeof(int64_t) * (size_t)n);
    int rank=(n*q)/100, lo=0, hi=n-1;
    // Exact order statistic; partition equal values together so repeated
    // frame periods finish in one pass. Do not sort unused ranks.
    while (lo<hi) {
        int64_t pivot=v[lo+(hi-lo)/2];
        int lt=lo, i=lo, gt=hi;
        while (i<=gt) {
            int64_t x=v[i];
            if (x<pivot) { v[i++]=v[lt];v[lt++]=x; }
            else if (x>pivot) { v[i]=v[gt];v[gt--]=x; }
            else ++i;
        }
        if (rank<lt) hi=lt-1;
        else if (rank>gt) lo=gt+1;
        else return pivot;
    }
    return v[lo];
}
static int64_t work_p95(void) { return work_pct(95); }
// The ceiling of the steps (gfx_vk_present.c dm_fps_ceiling: the profile's fps_ceiling, 30 or 0 for none) holds presentation at 30 fps whatever interval the game asks for.
// Cardfight!! Vanguard Dear Days 2 presents at interval 1 (60 fps on the Switch) and steps by the time that really passed: its boot screens changed every 3.0 s at 60 and at
// 30 fps alike (screen recordings on the Odin 2), so a 30 cap halves the work without slowing the game
__attribute__((weak)) int dm_fps_ceiling(void) { return 0; }
static int fps_pin(void);
static int fps_cap_step(void) {
    static int s = -1;
    if (s < 0) { s = dm_fps_ceiling() == 30 ? 2 : 0; if (s) LOG("[perf] frame rate capped at 30 fps (the profile's fps_ceiling; porter's --fps60 lifts it)"); }
    return s;
}
uint64_t dm_present_period_adapt(uint64_t period) {
    int fixed = dm_graphics_target_fps();
    static int prev_fixed;
    if (fixed == -1) {
        if (prev_fixed != -1) {
            g_step = 0; g_nwork = g_nshown = g_ok_frames = 0;
            g_last_change = g_last_up = 0; prev_fixed = -1;
            LOG("[perf] live graphics target unlocked (no host pacing)");
        }
        g_game_period = 0;
        return 0;
    }
    if (fixed == 30 || fixed == 40 || fixed == 60) {
        if (fixed != prev_fixed) {
            g_nwork = g_nshown = g_ok_frames = 0; g_last_change = g_last_up = 0;
            LOG("[perf] live graphics target %d fps (adaptive downshift bypassed)", fixed);
            prev_fixed = fixed;
        }
        g_step = fixed == 30 ? 2 : fixed == 40 ? 1 : 0;
        g_game_period = (uint64_t)STEPS[g_step];
        return g_game_period;
    }
    if (prev_fixed) {
        // Returning to automatic must not inherit the last manually
        // selected 30/40 step, nor the previous mode's work history.
        g_step = fps_cap_step();
        g_nwork = g_nshown = g_ok_frames = 0;
        g_last_change = g_last_up = 0; g_up_hold = 2000000000;
        prev_fixed = 0;
    }
    g_game_period = period;
    if (!period) return period;
    if (!adaptive_enabled()) {
        g_step = fps_cap_step();   // the ceiling's present-thread wait is pacing, not work for ADPF load hints
        return g_step && (uint64_t)STEPS[g_step] > period ? (uint64_t)STEPS[g_step] : period;
    }
    if (g_step < fps_cap_step() && fps_pin() < 0) g_step = fps_cap_step();
    int64_t want = STEPS[g_step];
    return (uint64_t)want > period ? (uint64_t)want : period;   // never faster than the game asks
}
// The rate the frames are held to now (60, 40 or 30 fps): the frame generation needs it (its frame's period is never shorter than the rate allows, or a game held
// to 30 fps would be counted as one refresh short and the generation would ask for more frames than the panel can show)
int dm_perf_rate_fps(void) {
    int fixed = dm_graphics_target_fps();
    if (fixed == -1) return 0;
    // STEPS stores rounded nanoseconds (60 Hz is 16666667 ns). Floor
    // division incorrectly advertises 59 FPS to LSFG/reconstruction.
    return fixed == 30 || fixed == 40 || fixed == 60 ? fixed :
        (int)((1000000000ll + STEPS[g_step]/2) / STEPS[g_step]);
}
static int fps_pin(void) { return g_fps_pin; }   // the presenting thread refreshes DM_FPS_PIN every 30 frames in game_mode_sync
// The frame's replay and GPU time (gfx_vk_present.c, before dm_perf_frame): the rate is judged on the largest of them and the presenting thread's work. With the
// replay on a thread of its own (DM_NVN_ASYNC) Xenoblade Chronicles 3's presenting thread worked ~8 ms a frame, the rate stepped up to 40 fps for frames
// of ~24 ms GPU time, and the display's switch to 120 Hz and the missed frames made 80-550 ms frames
static int64_t g_frame_cost, g_frame_gpu;
static _Atomic int64_t g_replay_mean;   // also above for replay_need; source-extraction fixtures start here
static int64_t g_gpu_mean;   // (also above, for turbo_auto; tests/test_perf_adaptive.py compiles only this part)
void dm_perf_frame_cost(int64_t replay_ns, int64_t gpu_ns) { g_frame_cost = replay_ns > gpu_ns ? replay_ns : gpu_ns; g_frame_gpu = gpu_ns;
    int64_t mean = atomic_load_explicit(&g_replay_mean, memory_order_relaxed);
    atomic_store_explicit(&g_replay_mean, replay_ns <= 0 ? 0 : mean > 0 ? mean + (replay_ns - mean) / 16 : replay_ns, memory_order_relaxed);
    if (gpu_ns > 0) g_gpu_mean = g_gpu_mean ? g_gpu_mean + (gpu_ns - g_gpu_mean) / 16 : gpu_ns; }
// The frame's work to the CPU hint: with the GPU's time where Android 15 takes it, and a load increase signalled (Android 16) when 3 frames in a row run over
// the period, at most every 0.5 s: the clocks then follow the whole frame and not only its CPU half. (Super Mario Odyssey on the Red Magic Astra fell from 60
// to 30-45 fps with the GPU at 222-443 MHz in the same scene; that device's GPU clock moved only with its FULL performance mode or its game menu, hints or not)
// pq: the wait for the present thread, left out of the CPU time where the GPU's time goes beside it (blocked, not CPU work); pace: the part of it that is a
// longer step's pacing, left out of the work judged over the period (counted, every frame at 40 or 30 fps was over the game's period and signalled)
static void hint_report(int64_t w, int64_t pq, int64_t pace, int64_t now, int64_t target) {
    if (H.report2) {
        AWorkDuration *d = g_wd;
        H.wd_start(d, now - w); H.wd_total(d, w); H.wd_cpu(d, w > pq ? w - pq : 0); H.wd_gpu(d, g_frame_gpu > 0 ? g_frame_gpu : 0); if (H.report2(g_hint, d)) H.report(g_hint, w);
    } else H.report(g_hint, w);
    static int over; static int64_t last;
    int64_t worst = w - pace > g_frame_gpu ? w - pace : g_frame_gpu;
    over = worst > target * 105 / 100 ? over + 1 : 0;
    if (H.increase && over >= 3 && now - last > 500000000ll && thermal_boost_allowed()) {
        last = now; int r = H.increase(g_hint, true, g_frame_gpu > target * 70 / 100, "frame over its period");
        static int n; if (n++ < 5) LOG("[perf] ADPF load increase signalled (work %.1f ms, GPU %.1f ms, target %.1f ms)%s", w / 1e6, g_frame_gpu / 1e6, target / 1e6, r ? " refused" : "");
    }
}
// The present owner supplies complete source GPU spans; only replay calls
// the hint API. The existing adaptive-rate estimates are kept independent.
static dm_adpf_gpu_history g_adpf_gpu=DM_ADPF_GPU_INIT;
static dm_adpf_report_queue g_adpf_reports;
static _Thread_local uint64_t g_adpf_ticket,g_adpf_epoch,g_adpf_replay_cpu;
static _Thread_local int g_adpf_cpu_known;
void dm_perf_source_gpu_publish(uint64_t ticket,uint64_t epoch,int64_t ns) {
    dm_adpf_gpu_publish(&g_adpf_gpu,ticket,epoch,ns);
}
static void hint_report_source(int64_t w,int64_t pq,int64_t pace,int64_t now,int64_t target,const dm_perf_work_sample *work) {
    (void)w;
    (void)pq;
    (void)pace;
    if(!dm_lifecycle_source_current(g_adpf_epoch,work->epoch))return;
    // Adjacent replay presents can be nearly simultaneous when a queued
    // source catches up. That interval is not this source's work envelope.
    int64_t wall=dm_adpf_source_wall(work->start,now);
    if (!wall) return;

    int complete;
    int64_t replay_ns = g_adpf_cpu_known && g_adpf_replay_cpu <= (uint64_t)INT64_MAX ?
        (int64_t)g_adpf_replay_cpu : -1;
    int64_t cpu = dm_adpf_participant_cpu(g_hint_tids,g_hint_n,work->producer_tid,
        work->producer_cpu_known ? work->producer_cpu_ns : -1,(int32_t)gettid(),
        replay_ns,wall,&complete);
    if(!H.report2&&!H.increase){
        if(cpu>0)H.report(g_hint,cpu);
        return;
    }
    dm_adpf_report sample={.ticket=g_adpf_ticket,.epoch=g_adpf_epoch,.target=target,
        .thread_revision=g_hint_thread_revision,.start=work->start,.wall=wall,.cpu=cpu,
        .cpu_complete=complete};
    if(!dm_adpf_report_push(&g_adpf_reports,sample)&&cpu>0)H.report(g_hint,cpu);
}
static void hint_source_drain(uint64_t ticket,uint64_t epoch) {
    static uint64_t previous,previous_epoch,previous_threads;
    static int64_t previous_target,last_increase;
    static unsigned cpu_run,gpu_run;
    if(!g_hint)return;
    dm_adpf_report r;
    int64_t now=perf_now();
    while(dm_adpf_report_next(&g_adpf_reports,&g_adpf_gpu,ticket,epoch,g_hint_target,g_hint_thread_revision,&r)){
        int structured=H.report2&&dm_adpf_report_structured(&r);
        if(structured){
            AWorkDuration *d=g_wd;
            H.wd_start(d,r.start);H.wd_total(d,r.wall);H.wd_cpu(d,dm_adpf_report_cpu_ns(&r));H.wd_gpu(d,r.gpu);
            structured = H.report2(g_hint,d) == 0;
        }
        // Older OS versions or rejected structured reports keep the
        // existing measured CPU fallback, without double-reporting cycles.
        if(!structured&&r.cpu>0)H.report(g_hint,r.cpu);
        if(previous_epoch!=r.epoch||previous_target!=r.target||
           previous_threads!=r.thread_revision||r.ticket-previous!=1)
            cpu_run=gpu_run=0;
        previous=r.ticket;previous_epoch=r.epoch;previous_target=r.target;
        previous_threads=r.thread_revision;
        int64_t limit=r.target+r.target/20;
        cpu_run=r.cpu>limit?(cpu_run<3?cpu_run+1:3):0;
        gpu_run=r.gpu_known&&r.gpu>limit?(gpu_run<3?gpu_run+1:3):0;
        if(H.increase&&(cpu_run>=3||gpu_run>=3)&&now-last_increase>500000000ll&&thermal_boost_allowed()){
            last_increase=now;
            H.increase(g_hint,cpu_run>=3,gpu_run>=3,"measured source workload over its period");
        }
        if(r.ticket%600==0||r.wall>50000000)
            LOG("[perf] ADPF_SOURCE source=%llu cpu_active_ns=%lld wall_ns=%lld gpu_span_ns=%lld gpu_known=%d structured=%d cpu_complete=%d",
                (unsigned long long)r.ticket,(long long)r.cpu,(long long)r.wall,(long long)r.gpu,
                r.gpu_known,structured,r.cpu_complete);
    }
}
// The frames' time on screen (hle_nvn.c, 8 presents late; ms, -1 = discarded by the system, 0 = no reading): a frame shown longer than 1.5 periods of the step,
// or discarded, missed the display. Work over the period alone does not mean that: the swapchain holds a frame or two, so a frame a little over the period
// still reaches its vsync. Viractal at 60 fps (FPSLocker's unlock) stepped down to 40 on p90 work of 17.5-17.7 ms while it dropped 0-10 of 300 frames on
// screen at 60 with the rate held (DM_ADAPTIVE_FPS=0; work p50 6 ms, GPU 5-11 ms), and the player saw the counter fall into the 30s whenever the pieces moved
static uint8_t g_late[64]; static unsigned g_held_back;
// With display times (vk_refresh_ms) the intervals are whole vsyncs, and 1.5 periods sat on a vsync boundary at 60 fps on 120 Hz (25.0 ms against 25.0): the limit
// moves a quarter refresh past it, so the same frames count as with the hand-over times before. A stricter period + half a refresh counted every one-vsync miss:
// Unicorn Overlord's opening then showed 70-157 of 300 frames at 25 ms and stepped to 40 fps, where it had held 60 (about 50-54 fps on screen)
__attribute__((weak)) double vk_refresh_ms(void) { return 0; }
// A frame the game itself asked to hold longer (its present interval) is judged against that hold. Super Mario Bros. Wonder sets interval 2 for the frame after one
// that ran long (its own controller, main+0xcfd24) and 1 again: 133 times in 50 s of its first level, and those 33.3 ms frames counted as late (29-36 of 64) stepped
// the rate down to 40 fps, where the paced frames ran longer still in the game's own measure and it asked for interval 2 more often
__attribute__((weak)) double dm_nvn_present_hold_ms(void) { return 0; }
void dm_perf_present(double iv_ms) {
    if (iv_ms == 0) return;
    double r = vk_refresh_ms(), hold = dm_nvn_present_hold_ms(), per = STEPS[g_step] / 1e6, lim = (hold > per ? hold : per) * 1.5 + r / 4;
    g_late[g_nshown++ % 64] = iv_ms < 0 || iv_ms > lim;
}
static int shown_late(void) {   // of the last 64 frames on screen, how many missed the display; -1 without readings (a device that gives no present times)
    int n = g_nshown < 64 ? g_nshown : 64, m = 0; if (n < 32) return -1;
    for (int i = 0; i < n; i++) m += g_late[i];
    return m * 64 / n;
}
static void adapt_frame(int64_t work, int64_t now) {
    int fixed = dm_graphics_target_fps();
    if (fixed == -1 || fixed == 30 || fixed == 40 || fixed == 60 || !adaptive_enabled()) {
        g_rate_conflict=(dm_rate_conflict){0};
        return;
    }
    // A long frame in which the replay and the GPU did next to nothing is a load (a loading screen, the game reading files on its main thread), not a frame the
    // rate could fit: it is not judged. Hades II's room changes gave ~10 frames of 28-680 ms with 0.3-0.4 ms of GPU work, the rate stepped down to 40 fps,
    // and each fight began at 40 until it climbed back 4 s later
    if (g_frame_cost > 0 && g_frame_cost < 1500000 && work > STEPS[g_step]) return;
    if (g_frame_cost > work) work = g_frame_cost;
    g_work_hist[g_nwork++ % 64] = work;
    { static unsigned k; if (++k % 600 == 0) LOG("[perf] adaptive frame rate: %.0f fps, frame work p50 %.1f / p90 %.1f / p95 %.1f ms (last %.1f ms); late on screen %d of 64, step-downs held back %u", 1e9 / STEPS[g_step], work_pct(50) / 1e6, work_pct(90) / 1e6, work_p95() / 1e6, work / 1e6, shown_late(), g_held_back); }
    int pin = fps_pin(); if (pin >= 0) {
        g_rate_conflict=(dm_rate_conflict){0};
        if (g_step != pin) { g_step = pin; g_last_change = now; g_nshown = 0; }
        return;
    }
    // Start the existing four-second settle at launch or when returning
    // to automatic; never judge boot frames against stale mode history.
    if (!g_last_change) { g_last_change=now; return; }
    int ceiling=fps_cap_step();
    if (dm_rate_conflict_update(&g_rate_conflict,g_step,ceiling,dm_nvn_interval_changes(),now)) {
        if (g_step!=ceiling) {
            LOG("[perf] guest interval controller owns automatic pacing; release host downshift to %.0f fps",1e9/STEPS[ceiling]);
            g_step=ceiling; g_last_change=now; g_last_up=0;
            g_nwork=g_nshown=g_ok_frames=0;
        }
        return;
    }
    // Judged on the 90th percentile of the last 64 frames' work, from 4 s after a change: the GPU and CPU clocks take a few seconds to rise for a shorter
    // period, and with the 95th percentile against 95% of the period NEO's crowd fell back from 40 to 30 fps within 2 s every time, though pinned at
    // 40 it held 24.4 ms frames (p90 work 24.9 ms, p95 frame time 34-36 ms: no worse than its 30 fps p95 of 35-37 ms)
    if (now - g_last_change < 4000000000ll) return;
    int64_t p90 = work_pct(90); if (!p90) return;
    int nsteps = (int)(sizeof STEPS / sizeof *STEPS);
    if (g_step + 1 < nsteps && p90 > STEPS[g_step] * 105 / 100) {
        // only when the frames miss the display too: at least 1 in 10 of the last 64 on screen (as the 90th percentile), or no readings to tell
        int late = shown_late(); if (late >= 0 && late < 7) g_held_back++;   // veto only the downshift: the chosen upshift percentile may still fit
        else {
            // back down soon after a step up: the next try waits twice as long (up to a minute), so the rate does not swing between two steps
            if (g_last_up && now - g_last_up < 10000000000ll) { g_up_hold = g_up_hold * 2 > 60000000000ll ? 60000000000ll : g_up_hold * 2; }
            g_step++; g_last_change = now; g_nwork = 0; g_nshown = 0; g_ok_frames = 0; LOG("[perf] adaptive frame rate: %.0f fps (frames p90 %.1f ms, late on screen %d of 64)", 1e9 / STEPS[g_step], p90 / 1e6, late); return; }
    }
    // Back up when the frames would fit the shorter period even at the clocks they get now: those clocks drop with the slack of the longer one (Viractal's board
    // took 14-16 ms a frame at 40 fps, p90 15.6, and 10-11 ms with 0 frames late at 60). A step up that does not fit shows on screen and steps back down (above)
    // DM_ADAPT_UP_PCT (start-up, default 90): the percentile of frame work judged for a step up. At the longer period the clocks drop and the work grows:
    // Unicorn Overlord's opening held 60 fps with 1-2 of 64 frames late, but once a load stepped it down to 40 its p90 stayed at 21-25 ms and it never went back
    // up (p50 14-15 ms). With 50 it tries the shorter period again; a try that does not fit misses the display and steps back down, and the next waits twice as long
    static int up_pct = -1; if (up_pct < 0) { const char *e = getenv("DM_ADAPT_UP_PCT"); up_pct = e && atoi(e) > 0 && atoi(e) < 100 ? atoi(e) : 90; }
    if (g_step > fps_cap_step() && (up_pct == 90 ? p90 : work_pct(up_pct)) < STEPS[g_step - 1]) { if (++g_ok_frames > 120 && now - g_last_change >= g_up_hold) { g_step--; g_last_change = g_last_up = now; g_nwork = 0; g_nshown = 0; g_ok_frames = 0; LOG("[perf] adaptive frame rate: %.0f fps (frames p90 %.1f ms)", 1e9 / STEPS[g_step], p90 / 1e6); } }
    else g_ok_frames = 0;
}
// hle_nvn.c, the first acquire after a present, right after its pacing wait. A frame's work is the time between two presents less that wait: what the
// render thread waited for besides the pacing (the game's main thread, its own syncs) is the frame's work too, or the hint would never ask for
// the clock a slow main thread needs
// pq_ns: the wait for the present thread (hle_nvn.c), left out of the work the adaptive rate judges (at 40 or 30 fps it is the longer period's pace, and counted
// it held the rate down for good) but kept in the work the CPU hint gets (with the replay on its own thread it is the replay's and the GPU's time as well:
// left out, Super Mario Odyssey's hint saw light frames and the clocks stayed at 1-2 GHz). At 60 fps it is not a pace but the display or the swapchain
// holding the frames back, and it stays in the work, or the rate could not step down for it. With the frame generation on it is longer by design (the present
// thread presents more images per game frame): it is a pace there too, or the rate steps down while the frame generation is running
static int64_t g_prev_present;
static uint64_t g_prev_epoch;
static pthread_mutex_t g_frame_work_mu = PTHREAD_MUTEX_INITIALIZER;
static dm_perf_work_sample g_frame_work;
static _Thread_local dm_perf_work_sample g_bound_frame_work;
static _Thread_local int g_bound_frame_set;
static _Thread_local void (*g_bound_hint_report)(int64_t,int64_t,int64_t,int64_t,int64_t,const dm_perf_work_sample *);
void dm_perf_frame_start(uint64_t pace_ns, uint64_t pq_ns) {
    uint64_t epoch = dm_front_lifecycle_epoch();
    dm_perf_work_sample work={.start=perf_now(),.pace=(int64_t)pace_ns,.pq=(int64_t)pq_ns,
        .epoch=epoch,.producer_cpu_start_ns=perf_thread_cpu(),.producer_tid=(int32_t)gettid()};
    pthread_mutex_lock(&g_frame_work_mu);
    g_frame_work = work;
    pthread_mutex_unlock(&g_frame_work_mu);
}
dm_perf_work_sample dm_perf_frame_take(void) {
    pthread_mutex_lock(&g_frame_work_mu);
    dm_perf_work_sample work=g_frame_work;
    g_frame_work=(dm_perf_work_sample){0};
    pthread_mutex_unlock(&g_frame_work_mu);
    if(work.start&&work.producer_tid==(int32_t)gettid()&&work.producer_cpu_start_ns>=0&&
       dm_lifecycle_source_current(work.epoch,dm_front_lifecycle_epoch())) {
        int64_t cpu=perf_thread_cpu();
        if(cpu>=work.producer_cpu_start_ns){
            work.producer_cpu_ns=cpu-work.producer_cpu_start_ns;
            work.producer_cpu_known=1;
        }
    }
    return work;
}
void dm_perf_frame_use(dm_perf_work_sample work) {
    g_bound_frame_work=work;
    g_bound_frame_set=1; // even an empty job sample must not consume the next acquire
}
// Called on the presenting thread right before a present; period in seconds (1/60, 1/30, ...).
void dm_perf_frame(double period) {
    uint64_t epoch = dm_front_lifecycle_epoch();
    dm_perf_work_sample work;
    if(g_bound_frame_set){work=g_bound_frame_work;g_bound_frame_set=0;}
    else work=dm_perf_frame_take();
    if (g_prev_epoch != epoch) { g_prev_present=0; adapt_epoch_reset(); }
    if (epoch & 1u) { g_prev_present = 0; g_prev_epoch = epoch; return; }
    game_mode_sync();   // reset the step before deciding which part of the previous wait was adaptive pacing
    int64_t p = period > 0 && period < 1 ? (int64_t)(period * 1e9) : 16666667, t = perf_now();
    // the CPU hint's target is the game's own period, not the adaptive one: with the longer target the CPU clocks drop until the work fills it,
    // and the work then never shows the room to step back up (NEO stayed at 30 fps with frames of 31 to 48 ms)
    if (g_game_period && (int64_t)g_game_period < p) p = (int64_t)g_game_period;
    hint_init(p);
    // Compare and report against the target Android has actually accepted.
    // A refusal is retried, but not on every frame of a sustained failure.
    static int64_t failed_target,retry_at;
    if(g_hint&&H.update&&p!=g_hint_target&&(p!=failed_target||t>=retry_at)) {
        int rc=H.update(g_hint,p);
        if(!rc){
            LOG("[perf] ADPF_TARGET accepted_ns=%lld previous_ns=%lld",(long long)p,(long long)g_hint_target);
            g_hint_target=p;failed_target=retry_at=0;
            ++g_hint_thread_revision;
        } else {
            if (p!=failed_target) LOG("[perf] ADPF_TARGET rejected_ns=%lld retained_ns=%lld result=%d",(long long)p,(long long)g_hint_target,rc);
            failed_target=p;retry_at=t+500000000ll;
        }
    }
    { static unsigned n; if (++n % 60 == 0) gpu_turbo(); }
    if (work.start && dm_lifecycle_source_current(work.epoch, epoch)) {
        int64_t w = g_prev_present ? t - g_prev_present - work.pace : t - work.start;
        int64_t pq = g_prev_present ? work.pq : 0, pace = dm_perf_pq_pace(pq);
        // With a known active epoch a long frame is real work/stall, not a
        // pause heuristic. Legacy frontends keep the old ambiguity guard.
        if (w > 0 && (epoch || w < 250000000)) {
            static unsigned work_reports;
            if(work.producer_cpu_known&&(++work_reports%600==0||w>50000000))
                LOG("[perf] ADPF_WORK producer_tid=%d replay_tid=%d acquire_ns=%lld producer_cpu_ns=%lld wall_ns=%lld pq_ns=%lld pace_ns=%lld",
                    work.producer_tid,(int)gettid(),(long long)work.start,(long long)work.producer_cpu_ns,
                    (long long)w,(long long)pq,(long long)pace);
            adapt_frame(w - pace > 0 ? w - pace : 0, t);
            if(g_hint){
                if(g_bound_hint_report)g_bound_hint_report(w,pq,pace,t,g_hint_target,&work);
                else hint_report(w,pq,pace,t,g_hint_target);
            }
        }
    }
    g_prev_present = t;
    g_prev_epoch = epoch;
    hint_threads_scan((int32_t)gettid());
}

// The window's frame rate: the game's rate, so the display can pick a mode it divides (60 / 120 Hz rather than 144 Hz for a 60 fps game).
void dm_perf_window(ANativeWindow *w, double fps) {
    if (!w || fps < 0) return;
    int r = ANativeWindow_setFrameRate(w, (float)fps, fps == 0 ? ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT : ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
    LOG("[perf] window frame rate %.0f fps%s", fps, r ? " refused" : "");
}


// Retain producer identity only for a current acquisition. A failed
// lookup of the same candidate is retried at most twice per second.
static void hint_producer_update(const dm_perf_work_sample *work,uint64_t epoch) {
    static int32_t rejected;
    static int64_t retry_at;
    if (g_hint_producer_epoch!=epoch) {
        g_hint_producer=0; rejected=0; retry_at=0;
    }
    g_hint_producer_epoch=epoch;
    if (!work || work->start<=0 || !dm_lifecycle_source_current(work->epoch,epoch) || work->producer_tid<=0) {
        g_hint_producer=0;
        return;
    }
    int32_t tid=work->producer_tid;
    if (g_hint_producer==tid) return;
    g_hint_producer=0;
    if (tid==rejected && perf_now()<retry_at) return;
    uint64_t ticks;
    if (task_ticks(tid,&ticks)) {
        g_hint_producer=tid; rejected=0; retry_at=0;
    } else {
        rejected=tid; retry_at=perf_now()+500000000ll;
    }
}

// Source-aware NVN entry point. The legacy GL path has no backend GPU join.
// when an Android performance hint session is unavailable. The replay owner
// must read the producer clock before dm_perf_frame_source consumes its job.
int64_t dm_perf_rs_producer_cpu_ns(uint64_t epoch) {
    if (!g_bound_frame_set || !g_bound_frame_work.producer_cpu_known ||
        !dm_lifecycle_source_current(g_bound_frame_work.epoch,epoch)) return -1;
    return g_bound_frame_work.producer_cpu_ns;
}
int64_t dm_perf_rs_gpu_ns(uint64_t ticket,uint64_t epoch) {
    int64_t ns;
    return dm_adpf_gpu_read(&g_adpf_gpu,ticket,epoch,&ns) ? ns : -1;
}
// Source-aware NVN entry point. The legacy GL path has no backend GPU join.
void dm_perf_frame_source(double period,uint64_t ticket,uint64_t cpu_ns,int cpu_known) {
    g_adpf_ticket=ticket;g_adpf_epoch=dm_front_lifecycle_epoch();
    // The immutable queued sample belongs to this source, not to the
    // next acquire on the producer. Do not sample all threads to learn it.
    hint_producer_update(g_bound_frame_set?&g_bound_frame_work:NULL,g_adpf_epoch);
    g_adpf_replay_cpu=cpu_ns;g_adpf_cpu_known=cpu_known;
    g_bound_hint_report=hint_report_source;
    dm_perf_frame(period);
    g_bound_hint_report=NULL;
    hint_source_drain(ticket,dm_front_lifecycle_epoch());
}

// Source hold, not generated output cadence. Explicit user caps/pins and
// ordinary game-requested intervals are not an adaptive slowdown.
__attribute__((weak)) int dm_nvn_frame_held(void) { return 0; }
static int turbo_frame_held(void) {
    if (dm_graphics_target_fps() || fps_pin() >= 0) return 0;
    return dm_nvn_frame_held() ||
           (adaptive_enabled() && g_step > fps_cap_step() && g_game_period &&
            (uint64_t)STEPS[g_step] > g_game_period);
}
