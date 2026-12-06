#ifndef DM_VK_EASU_HEADROOM_H
#define DM_VK_EASU_HEADROOM_H
#include <stdint.h>
#include <math.h>
enum { DM_EASU_BUDGET_UNKNOWN, DM_EASU_BUDGET_READY, DM_EASU_BUDGET_STRESSED };
// Only affirmative pressure is a demotion; incomplete data vetoes optional work.
static inline int dm_easu_headroom_gate(int fresh,int thermal,int stressed,uint32_t cadence_us,
        double replay_ms,int external_known,double external_ms,int display_known,double display_ms) {
    if (stressed || (fresh && thermal>=2)) return DM_EASU_BUDGET_STRESSED;
    if (!fresh || thermal<0 || !cadence_us || !external_known || !display_known ||
        !isfinite(replay_ms) || replay_ms<0.0 || !isfinite(external_ms) || external_ms<0.0 ||
        !isfinite(display_ms) || display_ms<0.0) return DM_EASU_BUDGET_UNKNOWN;
    // Conservative aggregate (stages may overlap). Reserve 15% of the real
    // source interval; never treat missing display or replay costs as zero.
    return replay_ms+external_ms+display_ms <= (double)cadence_us*0.00085 ?
        DM_EASU_BUDGET_READY : DM_EASU_BUDGET_STRESSED;
}
#endif
