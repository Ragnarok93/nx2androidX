// Included by gfx_vk_present.c. All policy state is owned by the serialized
// replay thread. The guest diagnostics counter can run ahead of this ticket.
unsigned dm_rs_live_config(void);
int dm_rs_target_fps(void);
int nvn_game_fps(void);
int vk_rs_live_available(void);
unsigned vk_rs_live_recorded(void);
int64_t dm_perf_rs_producer_cpu_ns(uint64_t epoch);
int64_t dm_perf_rs_gpu_ns(uint64_t ticket,uint64_t epoch);

enum { RS_SOURCE_DELAY=8, RS_SOURCE_SLOTS=16 };
typedef struct {
    uint64_t ticket,epoch;
    unsigned cpu_us,recorded;
} rs_source_row;
static rs_source_row g_rs_sources[RS_SOURCE_SLOTS];
static nx_rs_live_policy g_rs_source_policy;
static uint64_t g_rs_source_epoch;

static void rs_source_feedback(uint64_t ticket,uint64_t epoch,uint64_t replay_ns,int64_t producer_ns) {
    if (!vk_rs_live_available() || !ticket) return;
    unsigned packed=dm_rs_live_config();
    nx_rs_live_config cfg=nx_rs_live_unpack(packed);
    int adaptive=cfg.mode==NX_RS_ADAPTIVE;
    int fps=adaptive?dm_rs_target_fps():0;
    if (adaptive && !fps) fps=nvn_game_fps();
    nx_rs_live_policy next=g_rs_source_policy;
    unsigned target=100,cpu=0,gpu=0;
    uint64_t sample=0;
    if (adaptive) {
        // Resume at the last scale with a fresh window of GPU evidence.
        if (epoch!=g_rs_source_epoch || (epoch&1u)) {
            nx_rs_adaptive_requested(&next.adaptive,ticket);
            g_rs_source_epoch=epoch;
        }
        // Producer and replay can overlap. Pacing, queue backpressure and
        // fence waits are not active CPU demand on either thread.
        uint64_t ns=replay_ns;
        if (producer_ns>0 && (uint64_t)producer_ns>ns) ns=(uint64_t)producer_ns;
        rs_source_row *current=&g_rs_sources[ticket%RS_SOURCE_SLOTS];
        *current=(rs_source_row){ticket,epoch,replay_ns?vk_replay_work_us(ns):0,0};
        if (ticket>RS_SOURCE_DELAY && !(epoch&1u)) {
            sample=ticket-RS_SOURCE_DELAY;
            const rs_source_row *r=&g_rs_sources[sample%RS_SOURCE_SLOTS];
            if (r->ticket==sample && r->epoch==epoch && r->cpu_us &&
                sample>next.adaptive.after && nx_rs_percent(r->recorded)==next.adaptive.scale &&
                (next.adaptive.scale>=100 || nx_rs_recorded_passes(r->recorded))) {
                cpu=r->cpu_us;
                int64_t total=dm_perf_rs_gpu_ns(sample,epoch);
                if (total>0) gpu=vk_replay_work_us((uint64_t)total);
                else {
                    // Partial GPU time can prove overload but cannot establish
                    // spare budget for an increase. No fence/query wait here.
                    uint32_t elapsed,render;
                    if ((vk_replay_source_load_us(sample,&elapsed,&render)&VK_REPLAY_LOAD_GPU) &&
                        render>next.adaptive.budget_us) gpu=render;
                }
            }
        }
    }
    int changed=nx_rs_live_update(&next,packed,(unsigned)fps,ticket,sample,gpu,cpu,&target);
    if (changed && adaptive && g_rs_source_policy.initialized &&
        next.config==g_rs_source_policy.config && next.fps==g_rs_source_policy.fps &&
        target>g_rs_source_policy.adaptive.scale && !vk_quality_recovery_try(4000)) {
        // Consume the probe interval, preserving the current quality.
        next.adaptive.scale=g_rs_source_policy.adaptive.scale;
        changed=0;
    }
    if (changed) {
        if (!vk_rs_set_scale_request(target)) return;
        if (adaptive)
            VKLOG("[resolution] adaptive request=%u%% fps=%d sample=%llu gpu_us=%u cpu_us=%u",
                  target,fps,(unsigned long long)sample,gpu,cpu);
    }
    g_rs_source_policy=next;
}
static void rs_source_recorded(uint64_t ticket) {
    rs_source_row *r=&g_rs_sources[ticket%RS_SOURCE_SLOTS];
    if (r->ticket==ticket) r->recorded=vk_rs_live_recorded();
}
