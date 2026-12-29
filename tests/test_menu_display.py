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
        query = src[src.index('static void refresh_menu_display(ANativeActivity *a) {'):src.index('// ---- controllers attached:')]
        start = gfx.index('    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU', gfx.index('static void ov_render('))
        draw = gfx[start:gfx.index('    if (tbound)', start)]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'android_profile.h').write_text(android_profile.header(None), encoding='utf-8')
            source = root / 'display.c'
            source.write_text('\n'.join([STUBS, visibility, hit, query, DRAW, draw, CHECKS]), encoding='utf-8')
            exe = root / 'display'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
                            '-I', tmp, '-I', str(DM / 'android'), '-I', str(DM / 'host'),
                            str(source), '-lm', '-o', str(exe)], check=True)
            subprocess.run([str(exe)], cwd=tmp, check=True)


STUBS = r'''
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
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
static int objects[] = {0, 1, 2, 3};
typedef const struct Api *JNIEnv;
typedef struct { JNIEnv *env; jobject clazz; } ANativeActivity;
static int screen, frames, exception, fail;
static int check(JNIEnv *e) { (void)e; return exception; }
static void clear(JNIEnv *e) { (void)e; exception = 0; }
static int push(JNIEnv *e, int n) { (void)e; assert(n > 0); frames++; return 0; }
static void pop(JNIEnv *e, void *o) { (void)e; (void)o; frames--; }
static jclass cls(JNIEnv *e, jobject obj) { (void)e; return obj; }
static jmethodID method(JNIEnv *e, jclass c, const char *name, const char *sig) {
    (void)e;
    const char *names[] = {"", "getWindowManager", "getDefaultDisplay", "getDisplayId"};
    const char *sigs[] = {"", "()Landroid/view/WindowManager;", "()Landroid/view/Display;", "()I"};
    assert(*c > 0 && *c <= 3 && !strcmp(name, names[*c]) && !strcmp(sig, sigs[*c]));
    return c;
}
static jobject call(JNIEnv *e, jobject obj, jmethodID id) {
    (void)e; assert(id == obj && *id < 3);
    if (fail && *id == 2) { exception = 1; return 0; }
    return obj + 1;
}
static jint read_id(JNIEnv *e, jobject obj, jmethodID id) {
    (void)e; assert(*id == 3 && obj == id); return screen;
}
static const struct Api {
    int (*ExceptionCheck)(JNIEnv *); void (*ExceptionClear)(JNIEnv *);
    int (*PushLocalFrame)(JNIEnv *, int); void (*PopLocalFrame)(JNIEnv *, void *);
    jclass (*GetObjectClass)(JNIEnv *, jobject);
    jmethodID (*GetMethodID)(JNIEnv *, jclass, const char *, const char *);
    jobject (*CallObjectMethod)(JNIEnv *, jobject, jmethodID);
    jint (*CallIntMethod)(JNIEnv *, jobject, jmethodID);
} api = {check, clear, push, pop, cls, method, call, read_id};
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
int main(void) {
    JNIEnv env = &api;
    ANativeActivity a = {&env, &objects[1]};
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
    return 0;
}
'''
