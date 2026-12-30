"""Exercise the standalone display query, overlay and hit testing with a fake Android window."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from porter.upstream import android_profile

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class MenuDisplay(unittest.TestCase):
    def test_window_moves_and_overlay(self):
        src = (DM / 'android/front_android.c').read_text(encoding='utf-8')
        gfx = (DM / 'android/gfx_vk_present.c').read_text(encoding='utf-8')
        visibility = src[src.index('static int pad_input_visible('):src.index('void dm_pad_layer_set(')]
        hit = src[src.index('static int answer_mode('):src.index('// dragging the menu button:')]
        query = src[src.index('// The Activity looper is the sole writer.'):src.index('// ---- controllers attached:')]
        window = src[src.index('static void refresh_menu_display(ANativeActivity *a);'):src.index("// the player's window (jni_android.h)")]
        pause = src[src.index('static void on_pause('):src.index('// Back in front,')]
        resume = src[src.index('static void on_resume('):src.index('static void on_destroy(')]
        start = gfx.index('    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU', gfx.index('static void ov_render('))
        draw = gfx[start:gfx.index('    if (tbound)', start)]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'android_profile.h').write_text(android_profile.header(None), encoding='utf-8')
            source = root / 'display.c'
            source.write_text('\n'.join([STUBS, window, pause, resume, visibility, hit, query, DRAW, draw, CHECKS]), encoding='utf-8')
            exe = root / 'display'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
                            '-I', tmp, '-I', str(DM / 'android'), '-I', str(DM / 'host'),
                            str(source), '-lm', '-pthread', '-o', str(exe)], check=True)
            subprocess.run([str(exe)], cwd=tmp, check=True, timeout=10)


STUBS = r'''
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <sys/types.h>
#include "dm_display_info.h"
#include "overlay_layout.h"
#define LOG(...) ((void)0)
static _Atomic int g_set_overlay, g_overlay, g_pad_layer, g_pad_app, g_edit, g_running = 1;
static _Atomic int64_t g_menu_t;
static int layout, redraws;
static void dm_overlay_redraw(void) { redraws++; }
int dm_overlay_layout(void) { return layout; }
float dm_overlay_scale(void) { return 1; }
int dm_overlay_custom(int l, int i, float *x, float *y, float *s) {
    (void)l; (void)i; (void)x; (void)y; *s = 1; return 0;
}

// Android's Activity -> WindowManager -> Display chain. A failed lookup
// during detach must not expose a hidden control or leave a pending exception.
typedef int jint;
typedef int *jobject, *jclass, *jmethodID;
static int objects[] = {0, 1, 2, 3, 4};
typedef const struct Api *JNIEnv;
typedef struct { JNIEnv *env; jobject clazz; int sdkVersion; } ANativeActivity;
static ANativeActivity *g_act;
static int screen, frames, exception, fail, mode_id=1, arr=1, arr_queries, valid=1;
static float mode_hz=120;
typedef int ANativeWindow;
static ANativeWindow *g_win;
static int g_quit, g_host_up=1;
static void vk_window_lost(void){assert(!g_win);}
static void go_background(void){}
static void go_foreground(void){}
static void act_finish(ANativeActivity *a){(void)a;assert(0);}
static void host_start(ANativeActivity *a){(void)a;assert(0);}
static int data_setup(ANativeActivity *a){(void)a;assert(0);return 0;}
static uint64_t g_rate_window_generation=1;
static pthread_mutex_t g_win_mu=PTHREAD_MUTEX_INITIALIZER;
static int64_t now=1000000000;
static int64_t mono_ns(void){return now;}

// A cancellable, one-second timer on the Activity looper.
typedef int ALooper;
enum { ALOOPER_POLL_CALLBACK=-2, ALOOPER_EVENT_INPUT=1 };
#define itimerspec test_itimerspec
struct itimerspec {struct timespec it_interval, it_value;};
enum { TFD_CLOEXEC=1, TFD_NONBLOCK=2 };
static ALooper loop;
static int (*tick)(int,int,void *);
static int timer_open, timer_failure;
static ALooper *ALooper_forThread(void){return &loop;}
static int ALooper_addFd(ALooper *l,int fd,int ident,int events,int(*fn)(int,int,void *),void *data){
    assert(l==&loop && fd==5 && ident==-2 && events==1 && !tick && !data);
    if (timer_failure==3) return -1;
    tick=fn;return 1;
}
static void ALooper_removeFd(ALooper *l,int fd){assert(l==&loop && fd==5 && tick);tick=NULL;}
static int create_timer(int clock,int flags) {
    assert(clock==CLOCK_MONOTONIC && flags==(TFD_CLOEXEC|TFD_NONBLOCK) && !timer_open);
    if (timer_failure==1) return -1;
    timer_open=1;return 5;
}
static int set_timer(int fd,int opt,const struct itimerspec *t,void *old) {
    assert(fd==5 && !opt && !old && t->it_value.tv_sec==1 && t->it_interval.tv_sec==1);
    return timer_failure==2?-1:0;
}
static int read_timer(int fd,uint64_t *count,size_t n) {
    if (timer_failure==4) {errno=EAGAIN;return -1;}
    if (timer_failure==5) {errno=EBADF;return -1;}
    assert(fd==5 && timer_open && n==sizeof(*count));*count=1;return sizeof(*count);
}
static void close_timer(int fd){assert(fd==5 && timer_open && !tick);timer_open=0;}
#define timerfd_create create_timer
#define timerfd_settime set_timer
#define close close_timer
#define read read_timer

static int check(JNIEnv *e) { (void)e; return exception; }
static void clear(JNIEnv *e) { (void)e; exception = 0; }
static int push(JNIEnv *e, int n) { (void)e; assert(n > 0); frames++; return 0; }
static void pop(JNIEnv *e, void *o) { (void)e; (void)o; frames--; }
static jclass cls(JNIEnv *e, jobject obj) { (void)e; assert(!exception); return obj; }
static int methods[]={0,1,2,3,4,5,6,7,8};
static jmethodID method(JNIEnv *e, jclass c, const char *name, const char *sig) {
    (void)e; assert(!exception);
    const char *names[] = {"", "getWindowManager", "getDefaultDisplay", "isValid", "getDisplayId",
                           "getMode", "getModeId", "getRefreshRate", "hasArrSupport"};
    const char *sigs[] = {"", "()Landroid/view/WindowManager;", "()Landroid/view/Display;", "()Z", "()I",
                          "()Landroid/view/Display$Mode;", "()I", "()F", "()Z"};
    const int types[]={0,1,2,3,3,3,4,4,3};
    for (int i=1;i<=8;i++) if(!strcmp(name,names[i])) {
        assert(*c==types[i] && !strcmp(sig,sigs[i]));
        if(i==8) ++arr_queries;
        if(fail==i) {exception=1;return NULL;}
        return &methods[i];
    }
    assert(0);return NULL;
}
static jobject call(JNIEnv *e, jobject obj, jmethodID id) {
    (void)e;assert(!exception && (*id==1 || *id==2 || *id==5));
    if(fail==10){exception=1;return NULL;}
    return obj+1;
}
static jint read_id(JNIEnv *e, jobject obj, jmethodID id) {
    (void)e; (void)obj; assert(!exception && (*id==4 || *id==6)); return *id==4?screen:mode_id;
}
static int read_bool(JNIEnv *e,jobject obj,jmethodID id) {
    (void)e; (void)obj; assert(!exception && (*id==3 || *id==8));
    if(fail==9 && *id==8)exception=1;
    return *id==3?valid:arr;
}
static float read_rate(JNIEnv *e,jobject obj,jmethodID id){
    (void)e;assert(!exception && *obj==4 && *id==7);return mode_hz;
}
static const struct Api {
    int (*ExceptionCheck)(JNIEnv *); void (*ExceptionClear)(JNIEnv *);
    int (*PushLocalFrame)(JNIEnv *, int); void (*PopLocalFrame)(JNIEnv *, void *);
    jclass (*GetObjectClass)(JNIEnv *, jobject);
    jmethodID (*GetMethodID)(JNIEnv *, jclass, const char *, const char *);
    jobject (*CallObjectMethod)(JNIEnv *, jobject, jmethodID);
    jint (*CallIntMethod)(JNIEnv *, jobject, jmethodID);
    int (*CallBooleanMethod)(JNIEnv *, jobject, jmethodID);
    float (*CallFloatMethod)(JNIEnv *, jobject, jmethodID);
} api = {check, clear, push, pop, cls, method, call, read_id, read_bool, read_rate};
'''

DRAW = r'''
#define vkCmdBindDescriptorSets(...) ((void)0)
#define ov_theme_menu(...) (draws++)
#define ov_sprite(cb, i, x, y, size, alpha) do { assert((alpha) > 0); draws++; } while (0)
#define ov_glow(...) 0.f
static int draw_icon(int th, int menu) {
    int mode = dm_overlay_visible(), edit = g_edit, tbound = 0, draws = 0;
    float W = 1920, H = 1080, op = 0.6f;
'''

CHECKS = r'''
    return draws;
}
static void verify(ANativeActivity *a, int id, int visible, int pad) {
    screen = id;
    refresh_menu_display(a);
    assert(!exception && !frames);
    layout = 0;
    assert(dm_overlay_visible() == (pad ? 1 : visible ? 2 : 0));
    assert(draw_icon(0, -1) == visible && draw_icon(1, -1) == visible);
    assert(!draw_icon(0, 0) && !draw_icon(1, 0));  // modal panel
    // Test both aspect ratios on both displays, including the same window
    // dimensions before and after the move.
    for (layout = 0; layout < 2; layout++) {
        float w = layout ? 2400 : 1920, b[4];
        int checked = 0;
        for (int i = 0; i < OV_N; i++) {
            const ov_ctl *c = &OV_CTLS[i];
            if (c->kind != OV_MENU && c->btn != DM_BTN_A) continue;
            ov_box(c, w, 1080, b);
            int hit = ctl_at(b[0], b[1], w, 1080);
            assert(hit == ((c->kind == OV_MENU ? visible : pad) ? i : -1));
            checked++;
        }
        assert(checked == 2);
    }
}
static void *reader(void *unused) {
    (void)unused;
    for (int i=0;i<100000;++i) {
        dm_display_info d=dm_front_display_info();
        if(!d.valid) {assert(!d.refresh_ns && d.arr==-1);continue;}
        assert(!(d.generation&1));
        assert((d.display_id==0 && d.mode_id==1 && d.arr==-1 && d.refresh_ns==8333333) ||
               (d.display_id==7 && d.mode_id==4 && d.arr==0 && d.refresh_ns==16666667));
    }
    return NULL;
}
int main(void) {
    JNIEnv env = &api;
    ANativeActivity a = {&env, &objects[1], 35};
    ANativeWindow win=1;
    g_act=&a;
    on_resume(&a);
    assert(!dm_front_display_info().valid && !tick);
    on_window_created(&a,&win);
    assert(g_win==&win && tick);
    for (int switches = 0; switches < 4; switches++) {
        g_set_overlay = switches & 1; g_overlay = switches >> 1;
        int pad = switches == 3;
        redraws = 0;
        verify(&a, 0, 1, pad);
        g_menu_t = 42;
        verify(&a, 0, 1, pad);
        assert(g_menu_t == 42 && !redraws);
        verify(&a, 7, 0, pad);
        assert(!g_menu_t && redraws == 1);
        verify(&a, -1, 0, pad);
        fail = 1; verify(&a, 0, 0, pad); fail = 0;
        assert(redraws == 1);
        verify(&a, 0, 1, pad);
        assert(redraws == 2);
    }
    assert(tick && timer_open && !arr_queries);
    dm_display_info phone=dm_front_display_info();
    assert(phone.valid && phone.display_id==0 && phone.mode_id==1 &&
           phone.arr==-1 && phone.refresh_ns==8333333);
    a.sdkVersion=36;
    mode_hz=59.94f; mode_id=3; screen=7;
    uint64_t old_vote=g_rate_window_generation;
    assert(tick(5,1,NULL)==1 && g_rate_window_generation==old_vote+1);
    dm_display_info ext=dm_front_display_info();
    assert(ext.valid && ext.display_id==7 && ext.arr==1 && ext.mode_id==3);
    assert(ext.generation!=phone.generation && ext.refresh_ns==(uint64_t)(1e9/59.94f+0.5));
    now+=1000000000;
    assert(tick(5,1,NULL)==1 && dm_front_display_info().generation==ext.generation);
    mode_hz=60;mode_id=4;arr=0;
    assert(tick(5,1,NULL)==1 && g_rate_window_generation==old_vote+1);
    dm_display_info next=dm_front_display_info();
    assert(next.valid && next.refresh_ns==16666667 && next.arr==0 && next.generation!=ext.generation);
    now+=4000000000;
    assert(!dm_front_display_info().valid && !dm_front_display_info().refresh_ns);
    assert(tick(5,1,NULL)==1 && dm_front_display_info().generation!=next.generation);
    for(fail=1;fail<=10;fail++){
        refresh_menu_display(&a);assert(!exception && !frames);
        dm_display_info d=dm_front_display_info();
        assert(d.arr==-1 && d.valid==(fail==8||fail==9));
    }
    fail=0;
    mode_hz=NAN;refresh_menu_display(&a);assert(!dm_front_display_info().valid);
    mode_hz=0;refresh_menu_display(&a);assert(!dm_front_display_info().valid);
    mode_hz=60;valid=0;refresh_menu_display(&a);assert(!dm_front_display_info().valid);
    valid=1;refresh_menu_display(&a);assert(dm_front_display_info().valid);
    on_pause(&a);
    assert(!tick && !timer_open && !dm_front_display_info().valid);
    on_window_changed(&a,&win);assert(!tick && !dm_front_display_info().valid);
    on_resume(&a);assert(tick && dm_front_display_info().valid);
    on_window_destroyed(&a,&win);
    assert(!tick && !timer_open && !dm_front_display_info().valid);
    assert(!display_tick(5,1,NULL));
    // Polling failure can never prevent a fresh native event from updating
    // the route. Once the timer is gone, the last observation still expires.
    for(timer_failure=1;timer_failure<=3;++timer_failure){
        on_window_created(&a,&win);
        assert(!tick && !timer_open && dm_front_display_info().valid);
        now+=4000000000;
        assert(!dm_front_display_info().valid);
        on_window_destroyed(&a,&win);
    }
    on_window_created(&a,&win);
    assert(tick(5,1,NULL)==1 && tick && timer_open);
    timer_failure=5;
    assert(!tick(5,1,NULL) && !tick && !timer_open && !dm_front_display_info().valid);
    // A reader may miss a sample but may never combine two displays.
    pthread_t thread;assert(!pthread_create(&thread,NULL,reader,NULL));
    for (int i=0;i<50000;++i) display_publish(i&1?phone:next);
    assert(!pthread_join(thread,NULL));
    return 0;
}
'''
