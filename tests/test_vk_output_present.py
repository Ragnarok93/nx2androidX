"""Execute the production present_window against recording external boundaries."""
import pathlib, subprocess, tempfile, unittest
ROOT=pathlib.Path(__file__).resolve().parents[1]
class OutputPresent(unittest.TestCase):
    def test_real_generated_redraw_and_fallback(self):
        code=(ROOT/'nxnative/dm/android/gfx_vk_present.c').read_text()
        start=code.index('static void present_window(')
        end=code.index('\n}',start)+2
        src=r'''
#include <stdint.h>
#include <assert.h>
#include "../gfx/nvn/gfx_vk_resolution_range.h"
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include "gfx_vk_reconstruction_limits.h"
#include "gfx_vk_output_target.h"
#include "gfx_vk_source_continuity.h"
#include "gfx_vk_native_fifo.h"
#include "gfx_vk_flow_budget.h"
#include "gfx_vk_capture_scale.h"
#include "gfx_vk_present_admission.h"
#include "gfx_vk_present_slot.h"
static uint32_t g_pi;
static dm_present_acquire_history g_acquire_history;
static unsigned g_present_fence_ready,g_fg_wsi_relief;
static unsigned slot_mask=255, fg_capacity_seen;
static void dm_fg_set_present_capacity(unsigned n){assert(n<=3);fg_capacity_seen=n;}
static void dm_fg_set_present_compose_ns(uint64_t n){(void)n;}
static int present_slot_ready(unsigned slot){assert(slot<8);return !!(slot_mask&(1u<<slot));}
#include "gfx_vk_present_cpu_timing.h"
#include "gfx_vk_source_budget.h"
#include "gfx_vk_recon_headroom.h"
#include "spatial_upscaler.h"
#include "gfx_vk_menu_recon.h"
#include "gfx_vk_fg_coordination.h"
static dm_recon_menu_status g_menu_recon;
static dm_fg_menu_status g_menu_fg;
static struct {int panel;} g_ov;
typedef struct {uint32_t width,height;} VkExtent2D;
typedef int VkFormat,VkFence,VkImage,VkImageView;
#define VK_NULL_HANDLE 0
typedef struct {uint32_t w,h;VkFormat fmt;VkImage img;void *present_backing;} vkimg_t;
typedef struct {vkimg_t texture;VkFence last_use;} spatial_image;
typedef struct {int backing;} vk_reconstruction_input;
static dm_recon_continuity g_recon_source;
static dm_source_budget g_source_budget;
static dm_recon_headroom g_recon_headroom;
static struct {uint64_t ticket,last_real_ticket;dm_flow_budget policy;} g_flow;
#define SP_OUTPUT 0
#define SP_INTERMEDIATE 1
static struct {
    unsigned replay_flags;
    int flow_pressure, explicit_target, supersampling, live_sources, encoding, report_physical, measured_mode, report_sharpness_requested, report_sharpness_applied, measured_history_reset;
    VkExtent2D report_input, report_allocated, measured_input, measured_output, resolve_extent;
    VkImage report_image;
    int report_crop[4], report_recorded;
    uint64_t report_completed_ticket;
    uint64_t retry_after, rcas_retry_after, ticket, coordination_deferred_ticket, temporal_inapplicable_ticket, measured_ticket, measured_epoch, measured_history_epoch, report_alloc_wait_ns, report_slot_wait_ns;
    unsigned flow_cadence_us, measured_cadence, report_alloc_attempts, report_allocations, report_alloc_waits;
    double flow_budget_ms, gpu_ms, measured_budget, measured_stage_ms[4];
    int motion_view, motion_native;
    spatial_image image[2];
} g_spatial;
static int vk_replay_failure(void) { return 0; }
static int g_present_failed,g_want=37,g_sfmt=37,spatial_requested,spatial_active;
static const char *spatial_reason;
static _Atomic uint64_t g_fg_out_ns,g_hud_last_ns;
static uint64_t g_committed_last_present_ns, fake_now;
static uint64_t mono_ns(void){return fake_now;}
static uint64_t g_pace_target,g_pace_ideal,g_pace_anchor;
static uint32_t g_pace_id,g_pace_anchor_first;
static vk_native_fifo_guard g_native_fifo;
static int g_pace_source_recovery;
static unsigned fg_cancelled,temporal_cancelled;
static int g_native_consumers;
static void *expected_backing;
static int vk_native_present_submit(int *registry,VkFence fence,void *backing) {
    assert(registry==&g_native_consumers && fence==44 && backing==expected_backing);
    return 1;
}
#define die(...) abort()
#define VKLOG(...) ((void)0)
static _Atomic int g_fg_images;
static int configured=2160,mode=SP_SGSR2,force_fail,fail_resolve,fg_on=1,native_rcas;
static spatial_image resolve;
static uint64_t resolved_ticket;
static unsigned rec_calls,fg_calls,present_calls,capture_calls,reset_flags,poll_calls;
static uint64_t early_source;
static void present_source_submitted(uint64_t ticket){assert(ticket && !present_calls);early_source=ticket;}
static uint64_t polled_ticket;
static void pace_poll(uint64_t ticket){assert(ticket && ticket!=polled_ticket);++poll_calls;polled_ticket=ticket;}
static VkExtent2D rec_target,fg_input,display={1920,1080};
static VkImage fg_image;
static int reject_generated, gen_count=1, suppress_fg;
static int motion_seen,native_seen;
static unsigned fg_encoding;
static VkExtent2D g_sext={1920,1080},g_next={1920,1080};
static uint64_t present_fg_compose_cost(int w,int h,VkExtent2D pic){(void)w;(void)h;(void)pic;return 1000000;}
static struct {VkImage image;unsigned slot;int w,h,meta,flip;VkExtent2D display;uint64_t ticket,deadline;double period;} observed[4];
static vk_capture_scale_present_sample cap;
int dm_recon_output_height(void){return configured;}
int dm_spatial_mode(void){return mode;}
int dm_fsr_sharpness(void){return 50;}
int dm_perf_rate_fps(void){return 30;}
static int dm_fg_wants_input(void){return fg_on;}
static int dm_fg_quality_busy(void){return 0;}
static void vk_quality_recovery_fg_busy(int busy){assert(!busy);}
static void vk_quality_recovery_fg_cancel(void){++fg_cancelled;}
static void vk_quality_recovery_temporal_cancel(void){++temporal_cancelled;}
static uint64_t dm_fg_budget_signature(void){return (uint64_t)fg_on;}
static uint64_t vk_refresh_cycle_ns(void){return 16666667;}
static double vk_replay_source_ms(uint64_t ticket){(void)ticket;return -1.;}
static unsigned dm_menu_rs_recorded(void){return 0;}
static void dm_fg_prepare_workload(uint64_t key,uint64_t ns,int blocked){(void)key;(void)ns;(void)blocked;}
static void dm_fg_shadow_present(int real,int generated,uint64_t ticket,uint64_t workload){(void)real;(void)generated;(void)ticket;(void)workload;}
typedef struct {const char *reason;double period_ms,measured_ms;uint64_t refresh_ns;unsigned planned,warm_streak;
    int requested_flow,active_flow;uint64_t submission_serial;dm_fg_timing timing,execution;dm_fg_governor_report governor;
    unsigned graph_phase,pending_flow,seed_policy,seed_count;
    uint64_t active_bytes,extra_bytes,build_limit;} dm_fg_decision;
static int test_flow=50;
static dm_fg_decision dm_fg_last_decision(void){return (dm_fg_decision){
    .reason=fg_on?"test fg":"disabled",.period_ms=33.333,.planned=fg_on?(unsigned)gen_count:0,
    .active_flow=fg_on?test_flow:0,.submission_serial=fg_on&&!suppress_fg?123:0};}
static spatial_image *spatial_display_resolved(uint64_t ticket){return resolved_ticket==ticket?&resolve:NULL;}
static int reconstruction_pressure(dm_flow_cadence cadence,uint64_t ticket){assert(cadence.period_us && ticket);return 0;}
static void vk_pipeline_prewarm_source(uint64_t ticket,uint64_t epoch,int stressed){(void)ticket;(void)epoch;(void)stressed;}
void vk_guest_flow_feedback(uint64_t ticket,uint64_t epoch,uint32_t cadence,int stressed){(void)epoch;assert(ticket&&cadence&&!stressed);}
void vk_guest_flow_external_cost(uint64_t ticket,uint64_t epoch,double ms){(void)epoch;assert(ticket&&ms>=0.);}
static void present_cost_collect(void){}
static void present_cost_begin(uint64_t t){assert(t);}
static void present_cost_close(uint64_t t){assert(t);}
static void adpf_publish_recent(uint64_t t){assert(t);}
static void present_cost_reset(void){}
static void spatial_collect_sources(void){}
static VkFormat present_window_format(VkFormat f){return f;}
static void swap_destroy(void){dm_recon_source_invalidate(&g_recon_source);g_spatial.ticket=0;}
static int swap_make(void){return 1;}
static VkExtent2D picture_extent(int w,int h){VkExtent2D p;dm_recon_picture_extent(w,h,display.width,display.height,&p.width,&p.height);return p;}
static spatial_image *spatial_reconstruct(vkimg_t *im,const int *raw,int flip,uint32_t w,uint32_t h,uint64_t ticket,const vk_reconstruction_input *physical){
    (void)flip;(void)physical;assert(polled_ticket==ticket && poll_calls==rec_calls+1);
    rec_calls++;rec_target=(VkExtent2D){w,h};
    spatial_requested=mode;g_spatial.report_input=(VkExtent2D){(unsigned)raw[2],(unsigned)raw[3]};
    g_spatial.ticket=0;g_spatial.coordination_deferred_ticket=0;g_spatial.temporal_inapplicable_ticket=0;resolved_ticket=0;spatial_active=SP_NATIVE;
    if(mode==SP_NATIVE&&native_rcas&&!force_fail){
        g_spatial.ticket=ticket;g_spatial.image[0].texture=(vkimg_t){(unsigned)raw[2],(unsigned)raw[3],im->fmt,22,NULL};
        return &g_spatial.image[0];
    }
    if(mode==SP_NATIVE||force_fail||!w||!h||(w==(unsigned)raw[2]&&h==(unsigned)raw[3]))return NULL;
    int downscale=w<=(unsigned)raw[2]&&h<=(unsigned)raw[3];
    if(downscale&&!g_spatial.explicit_target)return NULL;
    spatial_active=downscale?SP_BILINEAR:mode;g_spatial.ticket=ticket;g_spatial.image[0].texture=(vkimg_t){w,h,im->fmt,22,NULL};
    if(g_spatial.resolve_extent.width&&!fail_resolve){
        resolved_ticket=ticket;resolve.texture=(vkimg_t){g_spatial.resolve_extent.width,g_spatial.resolve_extent.height,im->fmt,55,NULL};}
    return &g_spatial.image[0];
}
static int dm_fg_frame(vkimg_t *im,const int *rect,int flip,unsigned encoding,unsigned reset,double period,VkImage gen[3],double *hold,double *out_period,VkFence *consumer,VkImageView motion,int native){
    motion_seen=motion;native_seen=native;
    (void)flip;(void)period;
    fg_encoding=encoding;
    fg_image=im?im->img:0;
    fg_calls++;fg_input=(VkExtent2D){(unsigned)rect[2],(unsigned)rect[3]};reset_flags=reset;
    if(!fg_on||!im||suppress_fg)return 0;
    for(int i=0;i<gen_count;i++)gen[i]=33+i;
    *hold=.01;*out_period=.01;*consumer=44;return gen_count;
}
static vk_present_cpu_timing g_present_cpu[2];
static vk_present_reject_timing g_present_reject[2][2];
static unsigned cpu_report_calls,display_report_calls;
static uint64_t display_report_ticket;
static void present_display_report(uint64_t t){assert(t);display_report_calls++;display_report_ticket=t;}
static int capture_enabled=1;
static void present_cpu_report(void){cpu_report_calls++;}
int vk_pass_dump_user_active(void){return capture_enabled;}
void vk_capture_scale_present(uint64_t ticket,vk_capture_scale_present_sample sample){assert(ticket);cap=sample;capture_calls++;}
static int present_one(vkimg_t *im,VkImage src,const int *crop,VkExtent2D picture,int flip,double period,uint64_t ticket,int meta,
                       uint64_t source_ticket,uint64_t deadline,const char **reason,VkFence source_dependency){
    (void)im;(void)source_dependency;assert(present_calls<4);unsigned i=present_calls++;observed[i].slot=g_pi++%8;
    assert(period<0?!source_ticket:source_ticket!=0);
    if(period>=0)assert(polled_ticket==source_ticket);
    if(ticket)assert(source_ticket==ticket);
    observed[i].image=src;observed[i].w=crop[2];observed[i].h=crop[3];observed[i].meta=meta;observed[i].display=picture;observed[i].flip=flip;observed[i].ticket=ticket;
    observed[i].period=period;observed[i].deadline=deadline;
    if(reason && reject_generated){*reason="generated acquire deadline";return 0;}
    return src != 11;
}
'''+code[start:end]+r'''
static vkimg_t src={1920,1080,37,11,NULL};
static void real(uint64_t ticket,int docked){present_calls=0;early_source=0;fake_now=ticket*33333333ull;present_window(&src,NULL,1.0/30,ticket,0,fake_now,docked,1,0,0,NULL);}
int main(void){
    g_spatial.motion_view=77;
    real(1,1);assert(!motion_seen);
    assert(fg_cancelled==1&&temporal_cancelled==1&&!g_pace_source_recovery);
    assert(rec_target.width==3840&&rec_target.height==2160); // must not inherit drawable limit
    assert(poll_calls==1&&polled_ticket==1);
    assert(rec_calls==1&&fg_calls==1&&fg_input.width==1920&&fg_input.height==1080);
    assert(display_report_calls==1&&display_report_ticket==1);
    assert(present_calls==2&&observed[0].image==33&&observed[1].image==55);
    for(unsigned i=0;i<2;i++)assert(observed[i].w==1920&&observed[i].h==1080&&observed[i].display.width==1920&&observed[i].display.height==1080&&!observed[i].flip);
    assert(observed[0].ticket==0&&observed[1].ticket==1);
    assert(fg_image==55&&resolve.last_use==44&&!g_spatial.image[0].last_use);
    assert(cap.reconstruction_submitted&&cap.actual_w==3840&&cap.actual_h==2160);
    assert(g_spatial.supersampling && g_spatial.resolve_extent.width==1920);
    assert(cap.final_source_w==1920&&cap.final_source_h==1080);
    assert(cap.present_accepted==1&&cap.generated_accepted==1);
    assert(g_menu_recon.valid&&g_menu_recon.output_pass==SP_SGSR2&&g_menu_recon.w==3840&&g_menu_recon.h==2160&&g_ov.panel==-1);
    char status[80];dm_recon_menu_label(&g_menu_recon,1,status,sizeof status);
    assert(!strcmp(status,"Last: 3840x2160"));
    dm_fg_menu_label(&g_menu_fg,status,sizeof status);assert(!strcmp(status,"Last graph: 50%"));
    assert(cap.fg_reason && !strcmp(cap.fg_reason,"test fg") && cap.fg_planned==1);
    // A paused setting change must not generate or reconstruct the old ticket.
    configured=1440;present_calls=0;
    present_window(&src,NULL,-1,1,1,33333333,1,1,0,0,NULL);
    assert(poll_calls==1&&polled_ticket==1); // redraw does not query feedback
    assert(rec_calls==1&&fg_calls==1&&capture_calls==1&&present_calls==1&&observed[0].w==1920&&observed[0].image==55);
    assert(g_menu_recon.w==3840&&g_menu_recon.h==2160); // paused change is not a real frame
    g_spatial.retry_after=121;g_spatial.rcas_retry_after=121;
    real(2,1);assert(!g_spatial.retry_after&&!g_spatial.rcas_retry_after);assert(rec_target.width==2560&&rec_target.height==1440&&reset_flags==DM_RECON_SOURCE_GEOMETRY);
    g_spatial.retry_after=122;g_spatial.rcas_retry_after=122;
    real(3,1);assert(!reset_flags&&g_spatial.retry_after==122&&g_spatial.rcas_retry_after==122);
    // An allocation failure keeps native presentation alive, with native FG input.
    test_flow=40;force_fail=1;real(4,1);assert(fg_image==11&&fg_input.width==1920&&fg_input.height==1080&&observed[1].image==11&&observed[1].flip);
    assert(!motion_seen);
    assert(!cap.reconstruction_submitted&&!cap.actual_w&&!cap.actual_h&&cap.final_source_w==1920);
    assert(!cap.present_accepted&&cap.generated_accepted==1&&g_pace_source_recovery);
    assert(atomic_load(&g_fg_images)==1);
    assert(g_menu_recon.w==2560&&g_menu_recon.h==1440); // failed real present cannot publish
    assert(g_menu_fg.scale==50);
    force_fail=0;configured=1080;real(5,1);assert(rec_target.width==1920&&observed[1].image==11);
    // Handheld 720p input still reconstructs to explicit 1440p; LSFG disabled.
    src.w=1280;src.h=720;configured=1440;fg_on=0;real(6,0);
    assert(g_spatial.supersampling && !g_spatial.resolve_extent.width);
    assert(rec_target.width==2560&&rec_target.height==1440&&present_calls==1&&observed[0].w==2560&&observed[0].display.width==1920);
    assert(reset_flags&(DM_RECON_SOURCE_MODE|DM_RECON_SOURCE_GEOMETRY));
    assert(!g_menu_fg.scale);dm_fg_menu_label(&g_menu_fg,status,sizeof status);assert(!strcmp(status,"Last: waiting"));
    // Off ignores the selected target, and Auto follows the actual surface.
    mode=SP_NATIVE;configured=2160;real(7,0);assert(rec_target.width==1920&&observed[0].image==11);
    assert(!g_spatial.supersampling);
    mode=SP_FSR1;configured=0;display=(VkExtent2D){2560,1440};real(8,0);assert(rec_target.width==2560&&observed[0].w==2560&&observed[0].display.width==2560);
    // Invalid or overflowing explicit targets never allocate, never resize the swapchain.
    configured=INT_MAX;real(9,0);assert(!rec_target.width&&!rec_target.height&&observed[0].image==11&&observed[0].display.width==2560);
    // Docked enlargement must route each selected backend's output into LSFG.
    src.w=1920;src.h=1080;display=(VkExtent2D){1920,1080};fg_on=1;
    const int modes[]={SP_BILINEAR,SP_FSR1,SP_SGSR1,SP_SGSR2};
    for(unsigned i=0;i<sizeof modes/sizeof modes[0];++i){
        mode=modes[i];configured=2160;real(10+2*i,1);
        assert(cap.active==mode&&cap.reconstruction_submitted&&fg_image==55);
        assert(cap.present_accepted==1&&cap.generated_accepted==1);
        configured=1080;real(11+2*i,1);
        assert(cap.active==SP_NATIVE&&!cap.reconstruction_submitted&&fg_image==11);
    }
    // The unresolvable frame remains renderable at its explicit output
    // target. LSFG sees a skipped source and can restart on recovery.
    configured=2160;fail_resolve=1;real(18,1);
    assert(present_calls==1&&fg_image==0&&observed[0].image==22);
    assert(cap.actual_w==3840&&cap.final_source_w==3840&&!cap.generated_accepted);
    fail_resolve=0;real(19,1);
    assert(present_calls==2&&fg_image==55&&cap.generated_accepted==1);
    configured=720;real(20,1);
    assert(cap.actual_w==1280&&cap.actual_h==720&&cap.active==SP_BILINEAR);
    assert(fg_input.width==1280&&fg_input.height==720&&observed[1].image==fg_image);
    assert(motion_seen==77&&!native_seen&&g_spatial.image[1].last_use==44);
    unsigned prior_encoding=fg_encoding;
    present_calls=0;
    present_window(&src,NULL,1.0/30,21,0,21*33333333,1,1,
        SP_REPLAY_TEMPORAL|SP_REPLAY_SHARPENED,0,NULL);
    assert(fg_encoding!=prior_encoding);
    dm_recon_menu_label(&g_menu_recon,0,status,sizeof status);
    assert(!strcmp(status,"Last: GSR 2 + Bilinear"));
    // An exceptional failure of a committed output must never allow
    // the real image to overtake it.
    gen_count=3;reject_generated=1;configured=2160;real(22,1);
    assert(present_calls==1&&observed[0].image==33&&observed[0].deadline==DM_PRESENT_COMMITTED_BATCH);
    assert(!cap.generated_accepted&&!cap.present_accepted&&g_pace_source_recovery);
    assert(atomic_load(&g_fg_images)==1);
    dm_recon_cost_row *cost;
    // A seed-only submit has no optional present but retains its query identity.
    reject_generated=0;gen_count=0;real(23,1);
    assert(present_calls==1&&observed[0].deadline==DM_PRESENT_RECOVERY_BATCH);
    cost=&g_recon_headroom.rows[23%DM_RECON_COST_SLOTS];
    assert(cost->ticket==23&&cost->serial==123&&!cost->generated&&!cost->known&&!cost->prospective_full);
    // Fully suppressed FG is known zero even though the graph remains enabled.
    suppress_fg=1;real(24,1);
    assert(present_calls==1&&observed[0].deadline==DM_PRESENT_COMMITTED_BATCH);
    cost=&g_recon_headroom.rows[24%DM_RECON_COST_SLOTS];
    assert(cost->ticket==24&&!cost->serial&&!cost->generated&&cost->known&&!cost->fg_ms&&!cost->prospective_full);
    dm_recon_menu_status empty={0};
    dm_recon_menu_label(&empty,0,status,sizeof status);assert(!strcmp(status,"Last: waiting"));
    assert(dm_recon_menu_publish(&empty,1,SP_NATIVE,0,0,1920,1080));
    dm_recon_menu_label(&empty,1,status,sizeof status);assert(!strcmp(status,"Last: 1920x1080 native"));
    assert(!dm_recon_menu_publish(&empty,1,SP_NATIVE,0,0,1920,1080));
    // Presentation instrumentation runs only at a captured source boundary.
    assert(!cpu_report_calls);
    real(600,1);assert(cpu_report_calls==1&&display_report_calls==2&&display_report_ticket==600);
    unsigned prior_capture=capture_calls;
    capture_enabled=0;g_present_cpu[0].calls=1;g_present_cpu[1].calls=2;
    g_present_reject[0][1].calls=3;g_present_reject[1][0].calls=4;
    real(601,1);
    assert(cpu_report_calls==1&&capture_calls==prior_capture&&display_report_calls==2);
    capture_enabled=1;real(602,1);assert(display_report_calls==3&&display_report_ticket==602);
    assert(!g_present_cpu[0].calls&&!g_present_cpu[1].calls);
    assert(!g_present_reject[0][1].calls&&!g_present_reject[1][0].calls);
    assert(poll_calls==rec_calls && polled_ticket==602);
    // Model a successfully submitted full batch even if presentation
    // fences become busy after generation. No post-generation truncation.
    suppress_fg=0;fg_on=1;gen_count=3;configured=2160;reject_generated=0;
    g_pi=7;slot_mask=(1u<<2);real(604,1);
    assert(present_calls==4&&observed[0].slot==7&&observed[1].slot==0&&observed[2].slot==1&&observed[3].slot==2);
    assert(cap.generated_accepted==3&&cap.present_accepted&&observed[3].ticket==604&&fg_capacity_seen==0);
    for(unsigned i=0;i<4;i++)assert(observed[i].deadline==DM_PRESENT_COMMITTED_BATCH);
    g_pi=7;slot_mask=1u<<0;gen_count=0;real(605,1);
    assert(present_calls==1&&observed[0].slot==0&&observed[0].ticket==605);
    assert(observed[0].deadline==DM_PRESENT_COMMITTED_BATCH);
    g_pi=7;slot_mask=0;real(606,1);
    assert(present_calls==1&&observed[0].slot==7&&observed[0].ticket==606);
    assert(!cap.generated_accepted&&cap.present_accepted);
    slot_mask=255;gen_count=1;
    // Native-size RCAS can render below the drawable size. The measured
    // query extent must join the real submission, not the display target.
    mode=SP_NATIVE;native_rcas=1;fg_on=0;src.w=1280;src.h=720;display=(VkExtent2D){1920,1080};
    real(607,0);
    assert(cap.reconstruction_submitted&&cap.actual_w==1280&&cap.actual_h==720);
    assert(rec_target.width==1920&&rec_target.height==1080);
    assert(dm_source_budget_recon(&g_source_budget,607,SP_NATIVE,1280,720,.7));
    // Native leased input can retire its source access before WSI when
    // reconstruction produces a distinct image, even with strict FG.
    src.present_backing=(void*)1;mode=SP_FSR1;configured=1440;fg_on=1;
    real(608,0);assert(early_source==608&&present_calls==2&&cap.generated_accepted==1);
    force_fail=1;fg_on=0;real(609,0);assert(!early_source&&present_calls==1&&observed[0].image==11);
    force_fail=0;src.present_backing=NULL;real(610,0);assert(!early_source&&present_calls==1);
    src.present_backing=(void*)1;real(611,0);assert(early_source==611&&present_calls==1);
    early_source=0;present_calls=0;
    present_window(&src,NULL,-1,611,1,611*33333333ull,0,1,0,0,NULL);
    assert(!early_source&&present_calls==1);
    // A proven later contiguous group can admit a full batch before dispatch.
    src=(vkimg_t){1920,1080,37,11,NULL};
    display=(VkExtent2D){1920,1080};mode=SP_FSR1;configured=2160;fg_on=1;native_rcas=0;
    g_fg_wsi_relief=2;gen_count=0;slot_mask=255;
    real(612,1);assert(!fg_capacity_seen&&g_fg_wsi_relief==1);
    real(613,1);assert(!fg_capacity_seen&&!g_fg_wsi_relief);
    g_pi=0;slot_mask=g_present_fence_ready=0x3c;gen_count=3;real(614,1);
    assert(fg_capacity_seen==3&&present_calls==4&&observed[0].slot==2&&observed[3].slot==5);
    assert(cap.generated_accepted==3&&cap.present_accepted);
    assert(atomic_load(&g_fg_images)==4);
    // Age is measured on the original source clock; an overdue real-only
    // source uses recovery even without a previous rejected real present.
    gen_count=0;present_calls=0;early_source=0;fake_now=615*33333333ull+62000000ull;
    assert(!g_pace_source_recovery);
    present_window(&src,NULL,1.0/30,615,0,615*33333333ull,1,1,0,0,NULL);
    assert(present_calls==1&&observed[0].deadline==DM_PRESENT_RECOVERY_BATCH);
    real(616,1);assert(present_calls==1&&observed[0].deadline==DM_PRESENT_COMMITTED_BATCH);
    // Native pre-RCAS reads must hold the original lease through FG.
    expected_backing=src.present_backing=(void*)1;
    g_spatial.motion_native=1;configured=0;native_rcas=1;mode=SP_NATIVE;gen_count=1;
    g_spatial.image[1].last_use=0;
    real(617,1);
    assert(motion_seen==77&&native_seen&&fg_image==22&&!g_spatial.image[1].last_use);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=pathlib.Path(d)/'case.c';p.write_text(src);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT/'nxnative/dm/android'),str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,cwd=d)
if __name__=='__main__':unittest.main()
