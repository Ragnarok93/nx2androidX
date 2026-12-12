#pragma once
#include <math.h>
#include <stdint.h>

// One peak per real source, not one vote per generated output. Treat a
// refresh interval as normal FIFO service. Two consecutive overruns give
// a lower bound on sustained WSI contention. Ignore isolated spikes and
// never add an overlapping GPU composition interval to the same wait.
typedef struct {
    uint64_t ticket, refresh, peak, previous;
} dm_present_acquire_history;
static inline void dm_present_acquire_note(dm_present_acquire_history *h,
        uint64_t ticket,uint64_t refresh,uint64_t elapsed) {
    if (!ticket || refresh<4000000 || refresh>40000000) {
        *h=(dm_present_acquire_history){0};
        return;
    }
    if (ticket!=h->ticket || refresh!=h->refresh) {
        uint64_t previous=refresh==h->refresh && ticket-1==h->ticket?h->peak:0;
        *h=(dm_present_acquire_history){ticket,refresh,0,previous};
    }
    uint64_t excess=elapsed>refresh?elapsed-refresh:0;
    if (excess>refresh) excess=refresh;
    if (excess>h->peak) h->peak=excess;
}
static inline uint64_t dm_present_service_ns(const dm_present_acquire_history *h,
        uint64_t ticket,uint64_t refresh,uint64_t compose) {
    if (!ticket || ticket-1!=h->ticket || h->refresh!=refresh) return compose;
    uint64_t pressure=h->peak<h->previous?h->peak:h->previous;
    return pressure>compose?pressure:compose;
}

// Reserve time for the real image; a delayed optional image must not
// consume the whole batch's source cadence. All times are monotonic ns.
static inline uint64_t dm_present_optional_deadline(uint64_t source, double hold, unsigned count) {
    if (!source || !count || !isfinite(hold) || hold <= 0 || hold > .1 || count > 3) return 0;
    double batch = hold * (count + 1.0) * 1e9;
    uint64_t span = (uint64_t)batch;
    uint64_t reserve = span / 4 < 2000000 ? span / 4 : 2000000;
    span -= reserve;
    return source <= UINT64_MAX-span ? source+span : 0;
}
static inline uint64_t dm_present_optional_wait(uint64_t now, uint64_t deadline, double hold) {
    if (!deadline || now >= deadline || !isfinite(hold) || hold <= 0 || hold > .1) return 0;
    uint64_t interval = (uint64_t)(hold * 1e9), remaining = deadline-now;
    return remaining < interval ? remaining : interval;
}
// Even a zero-timeout acquire can overrun inside an Android WSI driver.
 // Back off optional output briefly after observed contention; never block
 // a real source or discard an already acquired image.
static inline uint64_t dm_present_radv_backoff_until(uint64_t start, uint64_t end, int optional, uint64_t refresh) {
    if (end < start) return 0;
    if (refresh < 4000000 || refresh > 40000000) refresh = 8333333;
    uint64_t limit = optional ? refresh : (2*refresh > 20000000 ? 2*refresh : 20000000);
    if (end-start <= limit) return 0;
    return end > UINT64_MAX-150000000 ? UINT64_MAX : end+150000000;
}
// The real source gets a larger finite WSI opportunity; never request an
// unbounded acquisition on a stalled or detached compositor.
static inline uint64_t dm_present_required_wait(uint64_t refresh) {
    if (refresh > 50000000) return 100000000;
    uint64_t wait = 2*refresh;
    return wait < 50000000 ? 50000000 : wait;
}
// Generated outputs are a chronological accepted prefix. The real image
// occupies the remaining interpolation interval, including skipped slots.
static inline double dm_present_real_period(double period, double hold, unsigned planned, unsigned accepted) {
    return planned && accepted <= planned && isfinite(hold) && hold > 0 ?
        hold * (planned+1.0-accepted) : period;
}

// Preserve the existing expired-deadline check when execution cost is
// unknown. A finite measured batch must finish before the optional cutoff.
static inline int dm_present_generation_fits(uint64_t now, uint64_t deadline, double cost_ms) {
    if (!deadline) return 1;
    if (now >= deadline) return 0;
    return !isfinite(cost_ms) || cost_ms <= 0 ||
        cost_ms < (deadline - now) / 1e6;
}

// During backlog recovery, skipped optional slots no longer reserve display
// time. Keep at least one output hold after the last scheduled image.
static inline double dm_present_recovery_period(double period, double hold,
        unsigned planned, unsigned accepted, uint64_t now, uint64_t deadline) {
    if (accepted < planned && deadline && now >= deadline && isfinite(hold) && hold > 0)
        return hold;
    return dm_present_real_period(period, hold, planned, accepted);
}

// The optional cutoff already reserves a separate real-frame interval.
// Include measured composition of the optional outputs themselves, not just
// the interpolation graph. No fresh cost means retain the old admission.
static inline int dm_present_generation_fits_composed(uint64_t now,uint64_t deadline,
        double cost_ms,unsigned generated,uint64_t compose_ns) {
    if(generated>3)return 0;
    if(!isfinite(cost_ms)||cost_ms<0)cost_ms=0;
    return dm_present_generation_fits(now,deadline,cost_ms+generated*(compose_ns/1e6));
}

// A generated image is committed once its GPU batch has been submitted.
// The sentinel distinguishes committed outputs from pre-generation budget
// calculations and from ordinary, non-FG presentation.
#define DM_PRESENT_COMMITTED_BATCH UINT64_MAX
// A real-only overdue source keeps committed WSI ownership/retry semantics
// but must not reserve another whole source interval while draining backlog.
#define DM_PRESENT_RECOVERY_BATCH (UINT64_MAX - UINT64_C(1))
static inline int dm_present_recovery_needed(uint64_t source,uint64_t now,double period) {
    if (!source || now<source || !isfinite(period)||period<=0||period>1.)return 0;
    uint64_t span=(uint64_t)(period*1e9),reserve=span/4<2000000?span/4:2000000;
    return now-source>=span-reserve;
}
#define DM_PRESENT_COMMITTED_BUDGET UINT64_C(200000000)
static inline int dm_present_committed_retry(int transient,unsigned attempts,uint64_t elapsed) {
    return transient && attempts<201 && elapsed<DM_PRESENT_COMMITTED_BUDGET;
}
static inline uint64_t dm_present_committed_wait(uint64_t requested,uint64_t elapsed) {
    if (elapsed>=DM_PRESENT_COMMITTED_BUDGET) return 0;
    uint64_t remaining=DM_PRESENT_COMMITTED_BUDGET-elapsed;
    return requested<remaining?requested:remaining;
}
static inline uint64_t dm_present_committed_due(uint64_t last,uint64_t now,double hold) {
    if (!last || !isfinite(hold) || hold<=0 || hold>.1) return now;
    uint64_t interval=(uint64_t)(hold*1e9+.5);
    if (last>UINT64_MAX-interval) return now;
    uint64_t due=last+interval;
    // Small recording delays must retain the scheduled phase too.
    uint64_t tolerance=interval/8;
    if(tolerance>1000000)tolerance=1000000;
    return due>=now || now-due<=tolerance ? due : now;
}

// Small host wake-up/lock jitter must not accumulate into a permanent
// output-rate reduction. Keep the scheduled phase only for a bounded
// error (at most 1 ms or one eighth of a period). Larger lateness rebases
// to the real enqueue time so a stalled FIFO cannot trigger a burst.
static inline uint64_t dm_present_committed_anchor(uint64_t due,uint64_t actual,double hold) {
    if (!due || actual<due || !isfinite(hold) || hold<=0 || hold>.1) return actual;
    uint64_t tolerance=(uint64_t)(hold*1e9/8);
    if (tolerance>1000000) tolerance=1000000;
    return actual-due<=tolerance?due:actual;
}
