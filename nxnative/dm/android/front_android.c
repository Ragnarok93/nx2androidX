// Android port: the host front end (dm/host/front.h), in two forms.
//   dmhost executable (adb shell): headless, the guest runs on the calling thread as on the Mac without DM_WINDOW; no window, no input, no text entry.
//   libdmhost.so in the app (a NativeActivity, no Java): ANativeActivity_onCreate lays out the game's files in the app's external files folder
//   (/sdcard/Android/data/<package>/files: mods/ = the rewritten modules, RomFS/, shaders.dmsv; env.txt = KEY=VALUE switches; log.txt = the log), keeps saves in
//   internal storage, and starts the host on a thread of its own. The window goes to the Vulkan backend's swapchain (dm_front_window); game controllers
//   (KEYCODE_BUTTON_*, sticks, triggers, hat) feed player 1's pad; touches go to the game's touch screen; shaking the device shakes player 1's controller;
//   leaving and coming back pauses as on iOS.
#include "dm.h"
#include "crash_trace.h"
#include "front.h"
#include "front_profile.h"
#include "radv_test_flags.h"
#include "radv_config_snapshot.h"
#include "gfx_vk_diag_session_files.h"
#include "dm_input.h"
#include "dm_display_info.h"
#include "overlay_layout.h"
#include "android_profile.h"
#include "spatial_upscaler.h"
#include "gfx_vk_output_target.h"
#include "gfx_vk_capture_scale.h"
#include "gfx_vk_fg_flow.h"
#include "gfx_vk_source_continuity.h"
#include "gfx_vk_resolution_live.h"
#include "saves_android.h"
#include "jni_android.h"
#include "driver_selection.h"
#include <math.h>
#include <time.h>
#include <android/asset_manager.h>
#include <android/configuration.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/window.h>
#include <android/native_window.h>
#include <android/sensor.h>
#include <errno.h>
#include <jni.h>
#include <pthread.h>
#include <sys/mman.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

void front_run(void (*guest)(void)) { guest(); }
void *front_metal_layer(void) { return NULL; }
int front_screen_max_fps(void) { return 0; }
void front_screen_match(int fps) { (void)fps; }
// front_text_input (the game's software keyboard, hle_swkbd.c) is further down, with the text entry

// ---------------- the app ----------------
static ANativeActivity *g_act;
static int g_play;   // the app's player (jni_android.c): no NativeActivity, the same core — jni_android.h
AAssetManager *dm_front_assets(void) { return g_act ? g_act->assetManager : NULL; }   // the APK's assets (overlay_theme.c: the gamepad's theme)
static pthread_mutex_t g_win_mu = PTHREAD_MUTEX_INITIALIZER;
static ANativeWindow *g_win;
ANativeWindow *dm_front_window(void) { pthread_mutex_lock(&g_win_mu); ANativeWindow *w = g_win; pthread_mutex_unlock(&g_win_mu); return w; }
// The replay thread must not dereference the present worker's borrowed
// window. Retain under the front lock only when a rate vote is needed.
static uint64_t g_rate_window_generation=1;
ANativeWindow *dm_front_window_vote_ref(uint64_t *seen,int changed) {
    pthread_mutex_lock(&g_win_mu);
    ANativeWindow *w=g_win;
    if (w && (changed || *seen!=g_rate_window_generation)) {
        ANativeWindow_acquire(w);
        *seen=g_rate_window_generation;
    } else w=NULL;
    pthread_mutex_unlock(&g_win_mu);
    return w;
}
__attribute__((weak)) void vk_window_lost(void) {}   // the backend lets go of the window's swapchain before the window goes
static void refresh_menu_display(ANativeActivity *a);
static void display_stop(void);
static int g_display_resumed, g_display_window; // Activity looper only
static void on_window_changed(ANativeActivity *a, ANativeWindow *w) { (void)w; refresh_menu_display(a); }
static void on_window_created(ANativeActivity *a, ANativeWindow *w) {
    g_display_window = 1;
    refresh_menu_display(a);
    pthread_mutex_lock(&g_win_mu); g_win = w; ++g_rate_window_generation; pthread_mutex_unlock(&g_win_mu);
}
static void on_window_destroyed(ANativeActivity *a, ANativeWindow *w) {
    (void)a; (void)w;
    g_display_window = 0;
    display_stop();
    pthread_mutex_lock(&g_win_mu); g_win = NULL; ++g_rate_window_generation; pthread_mutex_unlock(&g_win_mu);
    vk_window_lost();
}
// the player's window (jni_android.h): the reference passes over from Java (ANativeWindow_fromSurface), and
// dropping it destroys the swapchain before it returns, so the Surface can go while the game stays up
static ANativeWindow *g_jwin;
void dm_java_window_take(ANativeWindow *w) {
    if (!w) return;
    ANativeWindow_acquire(w);
    pthread_mutex_lock(&g_win_mu); g_jwin = w; g_win = w; ++g_rate_window_generation; pthread_mutex_unlock(&g_win_mu);
}
void dm_java_window_drop(void) {
    pthread_mutex_lock(&g_win_mu); ANativeWindow *w = g_jwin; g_jwin = NULL; g_win = NULL; ++g_rate_window_generation; pthread_mutex_unlock(&g_win_mu);
    vk_window_lost();
    if (w) ANativeWindow_release(w);
}

void dm_focus_set(int st); void dm_audio_suspend(int on); void guest_clock_freeze_for(int reason, int on); void dm_gfx_suspend(int on);
// ---- settings (the pause menu's), kept in the files folder as KEY=VALUE lines ----
static char g_root[512], g_settings_file[700];
const char *dm_front_root(void) { return g_root; }   // overlay_theme.c: the player's path has no APK assets, the theme comes from the pack's overlay/
static _Atomic int g_set_overlay = 1, g_set_rumble = 1, g_set_fps;   // gamepad, rumble, frame rate
static _Atomic int g_set_fg, g_set_fg_mult = 2, g_set_fg_flow = 75;
static _Atomic int g_set_fg_fixed=75,g_set_fg_preset=DM_FG_FLOW_ADAPTIVE;  // standalone FG preferences
static _Atomic unsigned g_set_rs_live=NX_RS_DEFAULT;
unsigned dm_rs_live_config(void) {return atomic_load(&g_set_rs_live);}
int vk_rs_live_available(void); unsigned vk_rs_live_recorded(void);
int dm_menu_rs_live(void) {return vk_rs_live_available();}
// GL and Vulkan consume the same menu settings at their own source-frame boundaries.
unsigned dm_gl_rs_percent(void);
int dm_menu_rs_mode(void) {
    return (int)nx_rs_live_unpack(dm_rs_live_config()).mode;
}
int dm_menu_rs_max(void) {return nx_rs_live_unpack(dm_rs_live_config()).max;}
unsigned dm_menu_rs_recorded(void) {
    unsigned gl=dm_gl_rs_percent();
    return gl ? gl | ((gl!=100u)<<NX_RS_PERCENT_BITS) : vk_rs_live_recorded();
}
static _Atomic int g_set_dyn, g_set_dyn_min = 70;             // requested true 3D dynamic-resolution mode and minimum percent
static _Atomic int g_set_rate;                                // selected actual source-frame target (30/40/60), -1 unlocked, 0 follows profile
static _Atomic int g_set_display_pacing;                      // 0 Auto, 1 Flexible, 2 Fixed
int dm_menu_display_pacing(void) { return atomic_load(&g_set_display_pacing); }
static _Atomic int g_set_rs_fps; // independent budget for titles without a guest frame-rate hook
static _Atomic int g_set_vivid;
static _Atomic int g_set_output_height; // 0 matches the drawable
static _Atomic int g_set_upscaler = SP_NATIVE, g_set_fsr_sharp = 50;
static _Atomic int g_set_rcas = -1;   // absent in legacy settings
void dm_fg_set(int on, int multiplier, int target_rate, int flow_pct);
static _Atomic int g_set_opacity = 60;   // the gamepad's opacity, percent (OV_OPACITY_MIN..MAX: the menu's Opacity slider)
static _Atomic int g_set_grid;   // the layout editor's Snap to grid
// the player's own layout (overlay_layout.h dm_overlay_custom): [0] the saved one (settings.txt ui= rows), [1] the layout editor's while it is open; per layout
// and control: x + 1, y + 1 in 1/10000 of the window's width and height (0 = the layout's place), the size factor in 1/1000 (0 = 1)
static _Atomic int g_cust[2][2][DM_AOV_N][3], g_cust_ver, g_edit;
static const char *const LAYOUT_NAMES[2] = {"tablet", "phone"};
static int ctl_named(const char *n) { for (int i = 0; i < OV_N; i++) if (!strcmp(OV_LAYOUTS[0][i].name, n)) return i; return -1; }
int dm_opmode(void); void dm_set_opmode(int m);   // hle_oe.c: 0 handheld, 1 docked; a change reaches the game as the Switch's operation mode notification
int dm_fps_lock_supported(void);
int dm_render_scale_supported(void);                 // loader: a real recompiler or Unreal CVar hook
int dm_graphics_dynamic_enabled(void) { return !dm_menu_rs_live() && atomic_load(&g_set_dyn) && dm_render_scale_supported(); }
int dm_graphics_scale_min_pct(void) { return atomic_load(&g_set_dyn_min); }
int dm_menu_drs_supported(void) { return dm_menu_rs_live(); }
int dm_menu_drs_enabled(void) { return dm_graphics_dynamic_enabled(); }
int dm_graphics_scale_actual_pct(void);             // hle_nvn: real internal scale, not final presentation size
int dm_menu_drs_actual(void) { return dm_render_scale_supported() ? dm_graphics_scale_actual_pct() : 100; }
int dm_menu_drs_min(void) { return dm_menu_rs_live()? (int)nx_rs_live_unpack(dm_rs_live_config()).min : atomic_load(&g_set_dyn_min); }  // host validates known Unreal CVar pairs by exact main build ID
int dm_graphics_target_fps(void) { return dm_fps_lock_supported() ? dm_zelda_elapsed_rate(atomic_load(&g_set_rate)) : 0; }
// Never turn a resolution budget into a guest clock override, even if a
// subsequent export gains support for a validated source frame-rate hook.
int dm_rs_target_fps(void) {
    int rate=atomic_load(&g_set_rate);
    if (dm_fps_lock_supported()) return rate;
    int budget=atomic_load(&g_set_rs_fps);
    return budget ? budget : rate==30 || rate==40 ? rate : 60;
}
int dm_menu_rate(void) { return dm_rs_target_fps(); }
int dm_menu_rate_supported(void) { return dm_fps_lock_supported(); }
static void fg_remember_selected(void) {
    int n=atomic_load(&g_set_fg_flow);
    if(n>0)atomic_store(&g_set_fg_fixed,n);
    else if(n<0)atomic_store(&g_set_fg_preset,n);
}
static void settings_load(void) {
    const char *fpstarget = getenv("DM_FPS_TARGET");
    int initial = fpstarget ? atoi(fpstarget) : DM_GAME_FPS_TARGET;
    atomic_store(&g_set_rate, initial == 30 || initial == 40 || initial == 60 ? initial : 0);
    const char *fg_env;
    if ((fg_env = getenv("DM_LSFG"))) atomic_store(&g_set_fg, atoi(fg_env) != 0);
    if ((fg_env = getenv("DM_LSFG_MULT"))) {
        int n = atoi(fg_env); atomic_store(&g_set_fg_mult, n < 2 ? 2 : n > 4 ? 4 : n);
    }
    if ((fg_env = getenv("DM_LSFG_FLOW"))) {
        int n = atoi(fg_env); atomic_store(&g_set_fg_flow,dm_fg_flow_normalize(n));
    }
    fg_remember_selected();
    if ((fg_env = getenv("DM_VIVID"))) atomic_store(&g_set_vivid, atoi(fg_env) != 0);
    if ((fg_env = getenv("DM_FSR"))) atomic_store(&g_set_upscaler, atoi(fg_env) ? SP_FSR1 : SP_NATIVE);
    if ((fg_env = getenv("DM_UPSCALER"))) {
        int mode = spatial_mode_restore(atoi(fg_env));
        if (spatial_mode_valid(mode)) atomic_store(&g_set_upscaler, mode);
    }
    if ((fg_env = getenv("DM_UPSCALE_OUTPUT_HEIGHT"))) {
        int height = dm_recon_parse_height(fg_env);
        if (height >= 0) atomic_store(&g_set_output_height, height);
    }
    if ((fg_env = getenv("DM_FSR_SHARPNESS"))) {
        int v = atoi(fg_env); atomic_store(&g_set_fsr_sharp, v < 0 ? 0 : v > 100 ? 100 : v);
    }
    if ((fg_env = getenv("DM_RCAS"))) atomic_store(&g_set_rcas, atoi(fg_env) != 0);
    char path[600], line[128];
    FILE *f = g_settings_file[0] ? fopen(g_settings_file, "r") : NULL;
    if (!f) {
        snprintf(path, sizeof path, "%s/settings.txt", g_root);
        f = fopen(path, "r");
    }
    int saved_upscaler = -1;
    if (!f) {
        atomic_store(&g_set_rcas, dm_rcas_restore(atomic_load(&g_set_rcas), dm_spatial_mode()));
        return;
    }
    while (fgets(line, sizeof line, f)) { int v; if (sscanf(line, "overlay=%d", &v) == 1) atomic_store(&g_set_overlay, v != 0); else if (sscanf(line, "rumble=%d", &v) == 1) atomic_store(&g_set_rumble, v != 0);
        else if (sscanf(line, "fps=%d", &v) == 1) atomic_store(&g_set_fps, v != 0);
        else if (sscanf(line, "docked=%d", &v) == 1) setenv("DM_OPMODE", v ? "1" : "0", 1);   // over env.txt's: the host reads it once, at its first query
        else if (sscanf(line, "opacity=%d", &v) == 1) atomic_store(&g_set_opacity, v < OV_OPACITY_MIN ? OV_OPACITY_MIN : v > OV_OPACITY_MAX ? OV_OPACITY_MAX : v);
        else if (sscanf(line, "grid=%d", &v) == 1) atomic_store(&g_set_grid, v != 0);
        else if (sscanf(line, "fg=%d", &v) == 1) atomic_store(&g_set_fg, v != 0);
        else if (sscanf(line, "fg_mult=%d", &v) == 1) atomic_store(&g_set_fg_mult, v < 2 ? 2 : v > 4 ? 4 : v);
        else if (sscanf(line, "fg_flow=%d", &v) == 1) atomic_store(&g_set_fg_flow,dm_fg_flow_normalize(v));
        else if (sscanf(line,"fg_fixed=%d",&v)==1 && v>=25 && v<=100)atomic_store(&g_set_fg_fixed,v);
        else if (sscanf(line,"fg_preset=%d",&v)==1 && dm_fg_flow_mode(v)==DM_FG_MODE_ADAPTIVE)atomic_store(&g_set_fg_preset,v);
        else if (sscanf(line, "vivid=%d", &v) == 1) atomic_store(&g_set_vivid, v != 0);
        else if (sscanf(line, "fsr=%d", &v) == 1) atomic_store(&g_set_upscaler, v ? SP_FSR1 : SP_NATIVE);
        else if (sscanf(line, "upscaler=%d", &v) == 1) {
            v = spatial_mode_restore(v);
            if (spatial_mode_valid(v)) saved_upscaler = v;
        }
        else if (!strncmp(line, "upscale_output_height=", sizeof("upscale_output_height=")-1)) {
            int height = dm_recon_parse_height(line + sizeof("upscale_output_height=")-1);
            if (height >= 0) atomic_store(&g_set_output_height, height);
        }
        else if (sscanf(line, "rcas=%d", &v) == 1 && (v == 0 || v == 1)) atomic_store(&g_set_rcas, v);
        else if (sscanf(line, "fsr_sharp=%d", &v) == 1) atomic_store(&g_set_fsr_sharp, v < 0 ? 0 : v > 100 ? 100 : v);
        else if (sscanf(line, "fps_mode=%d", &v) == 1 && (v == -1 || v == 30 || v == 40 || v == 60)) atomic_store(&g_set_rate, v);
        else if (sscanf(line, "display_pacing=%d", &v) == 1 && v >= 0 && v <= 2) atomic_store(&g_set_display_pacing, v);
        else if (sscanf(line,"rs_fps=%d",&v)==1 && (v==30 || v==40 || v==60)) atomic_store(&g_set_rs_fps,v);
        else if (sscanf(line, "rs_live=%d", &v) == 1 && v>0) {
            unsigned config=nx_rs_live_load((unsigned)v);
            if (config) atomic_store(&g_set_rs_live,config);
        }
        else if (sscanf(line, "dyn_scale=%d", &v) == 1) atomic_store(&g_set_dyn, v != 0);
        else if (sscanf(line, "dyn_min=%d", &v) == 1 && v >= 50 && v <= 95 && v % 5 == 0) atomic_store(&g_set_dyn_min, v);
        else if (!strncmp(line, "ui=", 3)) {   // ui=<layout>,<control>,<x>,<y>,<size>: x, y in 1/10000 of the window (-1 the layout's place), size in 1/1000
            char lay[16], name[32]; int x, y, z, l, i;
            if (sscanf(line + 3, "%15[^,],%31[^,],%d,%d,%d", lay, name, &x, &y, &z) != 5 || (i = ctl_named(name)) < 0) continue;
            for (l = 0; l < 2 && strcmp(lay, LAYOUT_NAMES[l]); l++) {}
            if (l == 2) continue;
            if (x >= 0 && x <= 10000 && y >= 0 && y <= 10000) { atomic_store(&g_cust[0][l][i][0], x + 1); atomic_store(&g_cust[0][l][i][1], y + 1); }
            if (z >= OVE_SCALE_MIN * 1000 && z <= OVE_SCALE_MAX * 1000) atomic_store(&g_cust[0][l][i][2], z);
        } else if (sscanf(line, "menu_x=%d", &v) == 1 && v >= 0 && v <= 10000) { int m = ctl_named("menu"); for (int l = 0; l < 2 && m >= 0; l++) atomic_store(&g_cust[0][l][m][0], v + 1); }   // before
        else if (sscanf(line, "menu_y=%d", &v) == 1 && v >= 0 && v <= 10000) { int m = ctl_named("menu"); for (int l = 0; l < 2 && m >= 0; l++) atomic_store(&g_cust[0][l][m][1], v + 1); }   // the editor
    }
    fg_remember_selected();
    if (saved_upscaler >= 0) atomic_store(&g_set_upscaler, saved_upscaler);
    atomic_store(&g_set_rcas, dm_rcas_restore(atomic_load(&g_set_rcas), dm_spatial_mode()));
    fclose(f);
}
static void settings_save(void) {
    char p[700], tmp[710];
    if (g_settings_file[0]) snprintf(p, sizeof p, "%s", g_settings_file);
    else snprintf(p, sizeof p, "%s/settings.txt", g_root);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w"); if (!f) { LOG("[RED] cannot write %s", tmp); return; }
    int upscaler = dm_spatial_mode();
    fprintf(f, "upscale_output_height=%d\nrcas=%d\n", dm_recon_output_height(), dm_rcas_enabled());
    fprintf(f, "overlay=%d\nrumble=%d\ndocked=%d\nfps=%d\nopacity=%d\ngrid=%d\nfg=%d\nfg_mult=%d\nfg_flow=%d\nfsr=%d\nupscaler=%d\nfsr_sharp=%d\nfps_mode=%d\ndyn_scale=%d\ndyn_min=%d\n", atomic_load(&g_set_overlay), atomic_load(&g_set_rumble), dm_opmode() != 0, atomic_load(&g_set_fps),
            atomic_load(&g_set_opacity), atomic_load(&g_set_grid), atomic_load(&g_set_fg), atomic_load(&g_set_fg_mult), atomic_load(&g_set_fg_flow),
            upscaler == SP_FSR1, upscaler, atomic_load(&g_set_fsr_sharp), atomic_load(&g_set_rate),
            atomic_load(&g_set_dyn), atomic_load(&g_set_dyn_min));
    fprintf(f,"fg_fixed=%d\nfg_preset=%d\n",atomic_load(&g_set_fg_fixed),atomic_load(&g_set_fg_preset));
    fprintf(f, "rs_fps=%d\n",atomic_load(&g_set_rs_fps));
    fprintf(f, "display_pacing=%d\n", dm_menu_display_pacing());
    fprintf(f, "vivid=%d\nrs_live=%u\n", atomic_load(&g_set_vivid),dm_rs_live_config());
    for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) {
        _Atomic int *c = g_cust[0][l][i]; int x = atomic_load(&c[0]), y = atomic_load(&c[1]), z = atomic_load(&c[2]);
        if ((x && y) || z) fprintf(f, "ui=%s,%s,%d,%d,%d\n", LAYOUT_NAMES[l], OV_LAYOUTS[0][i].name, x && y ? x - 1 : -1, x && y ? y - 1 : -1, z ? z : 1000);
    }
    fclose(f); rename(tmp, p);
}
// The standalone NativeActivity exposes one controller player (index zero).
// Keep the call sites in sync with haptics_android.c's per-player ABI.
void dm_haptics_android_start(JNIEnv *E, JavaVM *vm, jobject actctx, int on); void dm_haptics_android_tap(void); void dm_haptics_android_device_player(int player, int id); void dm_haptics_android_set(int on);
void dm_haptics_suspend(unsigned reason, int suspended);
__attribute__((weak)) void dm_overlay_redraw(void) {}   // the backend presents the last frame again (the pause menu changed while the game is held)

// ---- holding the game: in the background and while the pause menu is open. Its clock reads wait (reason 1) and its audio goes to the silent sink ----
static _Atomic int g_running, g_bg, g_menu;
static pthread_mutex_t g_hold_mu = PTHREAD_MUTEX_INITIALIZER; static int g_held;
// Publish a single epoch under the hold mutex, never take a Vulkan lock here.
static _Atomic uint64_t g_lifecycle_epoch = 2;
uint64_t dm_front_lifecycle_epoch(void) { return atomic_load(&g_lifecycle_epoch); }
static _Atomic int g_tx_on;   // text entry open (front_text_input): the game is held as by the menu
static void hold_sync(void) {
    pthread_mutex_lock(&g_hold_mu);
    int want = atomic_load(&g_bg) || atomic_load(&g_menu) || atomic_load(&g_tx_on);
    if (want != g_held) {
        g_held = want;
        atomic_store(&g_lifecycle_epoch, dm_lifecycle_next_epoch(atomic_load(&g_lifecycle_epoch), want));
        // the log says why the game is held: "audio suspended" alone reads like the app was sent to the background, and it sent the
        // wrong way once (a game's software keyboard opens: the panel is drawn over the last frame, the game waits for the text)
        if (want) { LOG("[hold] the game is held: %s", atomic_load(&g_bg) ? "the app is in the background" : atomic_load(&g_menu) ? "the pause menu is open" : "a text entry is open");
                    dm_movie_hold(1); dm_audio_suspend(1); guest_clock_freeze_for(1, 1); }
        else { LOG("[hold] the game runs again"); guest_clock_freeze_for(1, 0); dm_audio_suspend(0); dm_movie_hold(0); }
    }
    pthread_mutex_unlock(&g_hold_mu);
}
static void shake_sensor(int on);   // the accelerometer, off in the background (input, below)
static void go_background(void) { if (!atomic_load(&g_running) || atomic_exchange(&g_bg, 1)) return; dm_focus_set(2); dm_focus_set(3);   // through OutOfFocus, as a game sees HOME and then the suspension (front_mac.m does the same)
    hold_sync(); dm_gfx_suspend(1); shake_sensor(0); }
static void go_foreground(void) { if (!atomic_load(&g_running) || !atomic_exchange(&g_bg, 0)) return; dm_gfx_suspend(0); hold_sync(); dm_focus_set(2); shake_sensor(1); }
static void on_pause(ANativeActivity *a) { (void)a; g_display_resumed = 0; display_stop(); go_background(); }
// Back in front, the game is out of focus until the window has the input focus again (Android sends it after onResume): without this it stayed OutOfFocus for good,
// and Blasphemous 2's Unity, which asks for focus notifications, kept its title paused and ignored every press after a trip to another app. A window losing focus while in
// front (a system dialog, the notification shade) is OutOfFocus as on the Switch's HOME overlay
static void on_window_focus(ANativeActivity *a, int focused) { if (focused) refresh_menu_display(a); if (atomic_load(&g_running) && !atomic_load(&g_bg)) dm_focus_set(focused ? 1 : 2); }
// the player's lifecycle (jni_android.h): the same dance as the two callbacks above
void dm_java_lifecycle(int ev) {
    if (ev == 0) go_background();
    else if (ev == 1) go_foreground();
    else if (atomic_load(&g_running) && !atomic_load(&g_bg)) dm_focus_set(ev == 2 ? 1 : 2);   // 2 focus, 3 unfocus
}
// A save manager's request asked the app to end (ANativeActivity_onCreate): Activity.finish() when it is resumed, through JNI on the main thread.
// ANativeActivity_finish, from onCreate or from here, left the activity on the screen (Y700, Android 16), and porter's am start -W waited out its timeout
static int g_quit;
static void act_finish(ANativeActivity *a) {
    JNIEnv *E = a->env; jclass c = (*E)->GetObjectClass(E, a->clazz); jmethodID m = c ? (*E)->GetMethodID(E, c, "finish", "()V") : NULL;
    if (m) (*E)->CallVoidMethod(E, a->clazz, m);
    if (!m || (*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] [saves] Activity.finish() failed: the app ends itself"); _exit(0); }
}
// ---- where the game's files are: the folder the player picks ----
static void host_start(ANativeActivity *act);   // the host and the game (below)

// The data pack (the files the porter made) is in a folder the player chooses on the first start: the game asks with the
// system folder picker and keeps the path in its own folder, so the picker comes up only until there is one. Reading a
// folder on the shared storage needs the all-files access, which the player gives once (the manifest asks for it).
#define DS_DIR_FILE "data_dir.txt"      // in the app's own folder: the path the player picked
#define DS_MAX_URIS 16
static char g_data_dir[700];           // the folder with the game's files
static int g_host_up;                  // the host is running (the setup is over)
static _Atomic int g_java_pack_ready; // the Java importer has validated the private data tree

static int jni_all_files(ANativeActivity *a) {   // Environment.isExternalStorageManager()
    JNIEnv *E = a->env;
    jclass c = (*E)->FindClass(E, "android/os/Environment");
    if (!c) { (*E)->ExceptionClear(E); return 0; }
    jmethodID m = (*E)->GetStaticMethodID(E, c, "isExternalStorageManager", "()Z");
    if (!m) { (*E)->ExceptionClear(E); return 0; }
    jboolean r = (*E)->CallStaticBooleanMethod(E, c, m);
    if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); return 0; }
    return r ? 1 : 0;
}

static void jni_toast(ANativeActivity *a, const char *msg) {
    JNIEnv *E = a->env;
    jclass c = (*E)->FindClass(E, "android/widget/Toast");
    if (!c) { (*E)->ExceptionClear(E); return; }
    jmethodID make = (*E)->GetStaticMethodID(E, c, "makeText", "(Landroid/content/Context;Ljava/lang/CharSequence;I)Landroid/widget/Toast;");
    jmethodID show = (*E)->GetMethodID(E, c, "show", "()V");
    if (!make || !show) { (*E)->ExceptionClear(E); return; }
    jobject t = (*E)->CallStaticObjectMethod(E, c, make, a->clazz, (*E)->NewStringUTF(E, msg), 0);
    if (t) (*E)->CallVoidMethod(E, t, show);
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
}

static void jni_all_files_settings(ANativeActivity *a) {   // the settings page of the all-files access, for this app
    JNIEnv *E = a->env;
    jclass cls = (*E)->GetObjectClass(E, a->clazz);
    jmethodID getPkg = (*E)->GetMethodID(E, cls, "getPackageName", "()Ljava/lang/String;");
    char buf[300]; buf[0] = 0;
    if (getPkg) {
        jstring pkg = (*E)->CallObjectMethod(E, a->clazz, getPkg);
        if (pkg) {
            const char *c = (*E)->GetStringUTFChars(E, pkg, NULL);
            if (c) { snprintf(buf, sizeof buf, "package:%s", c); (*E)->ReleaseStringUTFChars(E, pkg, c); }
        }
    }
    jclass uriCls = (*E)->FindClass(E, "android/net/Uri");
    jmethodID parse = uriCls ? (*E)->GetStaticMethodID(E, uriCls, "parse", "(Ljava/lang/String;)Landroid/net/Uri;") : NULL;
    jobject uri = (uriCls && parse && buf[0]) ? (*E)->CallStaticObjectMethod(E, uriCls, parse, (*E)->NewStringUTF(E, buf)) : NULL;
    jclass intentCls = (*E)->FindClass(E, "android/content/Intent");
    jmethodID ctor = intentCls ? (*E)->GetMethodID(E, intentCls, "<init>", "(Ljava/lang/String;)V") : NULL;
    jobject intent = (intentCls && ctor) ? (*E)->NewObject(E, intentCls, ctor, (*E)->NewStringUTF(E, "android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION")) : NULL;
    if (intent && uri) {
        jmethodID setData = (*E)->GetMethodID(E, intentCls, "setData", "(Landroid/net/Uri;)Landroid/content/Intent;");
        if (setData) (*E)->CallObjectMethod(E, intent, setData, uri);
    }
    jmethodID start = (*E)->GetMethodID(E, cls, "startActivity", "(Landroid/content/Intent;)V");
    if (start && intent) (*E)->CallVoidMethod(E, a->clazz, start, intent);
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
}

static jobject g_data_field;          // the path field of the dialog (a global reference)
static int g_prompt_up;                // the dialog is on the screen

static JNIEnv *jni_attach(ANativeActivity *a) {   // the JNI environment of this thread
    JNIEnv *E = NULL;
    JavaVMAttachArgs args; memset(&args, 0, sizeof args);
    args.version = JNI_VERSION_1_6; args.name = "dmhost"; args.group = NULL;
    if (!a->vm || (*a->vm)->AttachCurrentThread(a->vm, &E, &args) != JNI_OK) return NULL;
    return E;
}

// The folder the pack is in, as the port wrote it into the APK (assets/nx2a-data.txt): the common case, and the
// player does not have to choose anything.
static void baked_data_dir(ANativeActivity *a, char *out, size_t cap) {
    out[0] = 0;
    AAssetManager *am = a->assetManager;
    if (!am) return;
    AAsset *as = AAssetManager_open(am, "nx2a-data.txt", AASSET_MODE_BUFFER);
    if (!as) return;
    off_t n = AAsset_getLength(as);
    if (n > 0 && n < 600) {
        char buf[600];
        AAsset_read(as, buf, n);
        buf[n] = 0;
        char *nl = strchr(buf, '\n'); if (nl) *nl = 0;
        snprintf(out, cap, "%s", buf);
    }
    AAsset_close(as);
}

static int jni_legacy_folder_ui(ANativeActivity *a, const char *initial) {
    JNIEnv *env = a->env;
    jclass clazz = (*env)->GetObjectClass(env, a->clazz);
    jmethodID method = clazz ? (*env)->GetMethodID(env, clazz, "chooseLegacyDataFolder", "(Ljava/lang/String;)V") : NULL;
    if (method) {
        jstring path = (*env)->NewStringUTF(env, initial);
        if (path) {
            g_prompt_up = 1;
            (*env)->CallVoidMethod(env, a->clazz, method, path);
            (*env)->DeleteLocalRef(env, path);
        }
    }
    if (clazz) (*env)->DeleteLocalRef(env, clazz);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        g_prompt_up = 0;
    }
    return g_prompt_up;
}

// A small dialog with a text field: the path of the folder with the game's files. The system's folder picker cannot
// be used here: a NativeActivity gets no onActivityResult, so the folder it returns never reaches the game.
static void jni_path_prompt(ANativeActivity *a, const char *initial) {
    JNIEnv *E = a->env;
    jclass bCls = (*E)->FindClass(E, "android/app/AlertDialog$Builder");
    jmethodID bCtor = bCls ? (*E)->GetMethodID(E, bCls, "<init>", "(Landroid/content/Context;)V") : NULL;
    jobject builder = (bCls && bCtor) ? (*E)->NewObject(E, bCls, bCtor, a->clazz) : NULL;
    jclass etCls = (*E)->FindClass(E, "android/widget/EditText");
    jmethodID etCtor = etCls ? (*E)->GetMethodID(E, etCls, "<init>", "(Landroid/content/Context;)V") : NULL;
    jobject field = (etCls && etCtor) ? (*E)->NewObject(E, etCls, etCtor, a->clazz) : NULL;
    if (!builder || !field) { if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E); return; }
    jmethodID setText = (*E)->GetMethodID(E, etCls, "setText", "(Ljava/lang/CharSequence;)V");
    if (setText) (*E)->CallVoidMethod(E, field, setText, (*E)->NewStringUTF(E, initial));
    if (g_data_field) (*E)->DeleteGlobalRef(E, g_data_field);
    g_data_field = (*E)->NewGlobalRef(E, field);
    jmethodID setTitle = (*E)->GetMethodID(E, bCls, "setTitle", "(Ljava/lang/CharSequence;)Landroid/app/AlertDialog$Builder;");
    if (setTitle) (*E)->CallObjectMethod(E, builder, setTitle, (*E)->NewStringUTF(E, "数据包文件夹"));
    jmethodID setView = (*E)->GetMethodID(E, bCls, "setView", "(Landroid/view/View;)Landroid/app/AlertDialog$Builder;");
    if (setView) (*E)->CallObjectMethod(E, builder, setView, field);
    jmethodID setPos = (*E)->GetMethodID(E, bCls, "setPositiveButton", "(Ljava/lang/CharSequence;Landroid/content/DialogInterface$OnClickListener;)Landroid/app/AlertDialog$Builder;");
    if (setPos) (*E)->CallObjectMethod(E, builder, setPos, (*E)->NewStringUTF(E, "确定"), NULL);   // no listener: the button closes the dialog
    jmethodID show = (*E)->GetMethodID(E, bCls, "show", "()Landroid/app/AlertDialog;");
    if (show) (*E)->CallObjectMethod(E, builder, show);
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
    g_prompt_up = 1;
}

// What the field says now
static int jni_field_text(ANativeActivity *a, char *out, size_t cap) {
    if (!g_data_field) return 0;
    JNIEnv *E = jni_attach(a);
    if (!E) return 0;
    int ok = 0;
    jclass etCls = (*E)->FindClass(E, "android/widget/EditText");
    jmethodID getText = etCls ? (*E)->GetMethodID(E, etCls, "getText", "()Landroid/text/Editable;") : NULL;
    jobject ed = (etCls && getText) ? (*E)->CallObjectMethod(E, g_data_field, getText) : NULL;
    jmethodID toStr = ed ? (*E)->GetMethodID(E, (*E)->GetObjectClass(E, ed), "toString", "()Ljava/lang/String;") : NULL;
    jstring s = (ed && toStr) ? (*E)->CallObjectMethod(E, ed, toStr) : NULL;
    if (s) {
        const char *c = (*E)->GetStringUTFChars(E, s, NULL);
        if (c) { snprintf(out, cap, "%s", c); (*E)->ReleaseStringUTFChars(E, s, c); ok = 1; }
    }
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
    (*a->vm)->DetachCurrentThread(a->vm);
    return ok;
}

static int data_dir_valid(const char *dir) {   // the data pack's own marker: every pack has one
    char p[800]; snprintf(p, sizeof p, "%s/nx2a-data.json", dir);
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int data_dir_save(ANativeActivity *a, const char *dir) {
    char path[800], staged[800];
    if (snprintf(path, sizeof path, "%s/%s", a->internalDataPath, DS_DIR_FILE) >= (int)sizeof path ||
        snprintf(staged, sizeof staged, "%s/.%s.new", a->internalDataPath, DS_DIR_FILE) >= (int)sizeof staged)
        return 0;
    FILE *file = fopen(staged, "w");
    if (!file) return 0;
    int ok = fprintf(file, "%s\n", dir) > 0 && fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (fclose(file)) ok = 0;
    if (ok && rename(staged, path) == 0) return 1;
    unlink(staged);
    return 0;
}

static int data_dir_load(ANativeActivity *a, char *out, size_t cap) {   // the folder from last time
    char p[800]; snprintf(p, sizeof p, "%s/%s", a->internalDataPath, DS_DIR_FILE);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    char line[700] = {0};
    if (!fgets(line, sizeof line, f)) { fclose(f); return 0; }
    fclose(f);
    char *nl = strchr(line, '\n'); if (nl) *nl = 0;
    if (!line[0]) return 0;
    snprintf(out, cap, "%s", line);
    return 1;
}

// The player writes the path into the dialog; this thread watches the field and starts the game when it holds a
// folder with the data pack in it.
static void *data_poll(void *arg) {
    ANativeActivity *a = arg; crash_thread_init();
    for (int i = 0; i < 1200; i++) {   // ten minutes
        usleep(500000);
        char path[700];
        if (!jni_field_text(a, path, sizeof path)) continue;
        if (!path[0] || !data_dir_valid(path)) continue;
        data_dir_save(a, path);
        snprintf(g_data_dir, sizeof g_data_dir, "%s", path);
        host_start(a);
        return NULL;
    }
    return NULL;
}

// The setup before the game starts: where the files are, the access to the shared storage, and the dialog.
static int data_setup(ANativeActivity *a) {
    // A self-contained game APK extracts its bundled pack into this app-private directory before NativeActivity starts.
    // Prefer it over the legacy external-folder picker: no shared-storage permission or companion -data folder is needed.
    char embedded[700]; snprintf(embedded, sizeof embedded, "%s/nx2a-data", a->internalDataPath);
    // Split-game exports now carry a descriptor and a Java SAF importer. The
    // native Activity must wait even if an OLD private pack exists: Java checks
    // the descriptor's manifest hash before accepting a cached import.
    AAsset *companion = AAssetManager_open(a->assetManager, "nx2a-companion.json", AASSET_MODE_BUFFER);
    if (companion) {
        AAsset_close(companion);
        if (!atomic_load(&g_java_pack_ready)) return 0;
        // On the same phone, Java may verify that the exported public data
        // folder is directly readable and writable. Avoid copying multi-GB
        // assets into private storage when that safe fast path works.
        if (g_data_dir[0] && data_dir_valid(g_data_dir)) return 1;
        if (data_dir_valid(embedded)) {
            snprintf(g_data_dir, sizeof g_data_dir, "%s", embedded);
            return 1;
        }
        LOG("[RED] [companion] Java reported data ready but the private pack is missing: %s", embedded);
        return 0;
    }
    if (data_dir_valid(embedded)) { snprintf(g_data_dir, sizeof g_data_dir, "%s", embedded); return 1; }
    // The Java Activity extracts this APK asset on a worker thread. Do not fall through to the
    // legacy shared-storage picker while extraction is in progress; Java calls embeddedPackReady().
    AAsset *export_mode = AAssetManager_open(a->assetManager, "nx2a-export-mode", AASSET_MODE_BUFFER);
    if (export_mode) { AAsset_close(export_mode); return 0; }
    if (g_data_dir[0] && data_dir_valid(g_data_dir)) return 1;
    char saved[700]; saved[0] = 0;
    if (data_dir_load(a, saved, sizeof saved) && data_dir_valid(saved)) {   // the folder of last time
        snprintf(g_data_dir, sizeof g_data_dir, "%s", saved);
        return 1;
    }
    char baked[700]; baked[0] = 0;
    baked_data_dir(a, baked, sizeof baked);
    if (baked[0]) {
        // The pack is where the port put it, on the shared storage: reading it needs the all-files access, and
        // without it the shared storage denies even a stat() of the folder (quietly, so the game would fall back
        // to an old pack). The access comes first, then the folder.
        if (!jni_all_files(a)) {
            jni_toast(a, "请允许存储访问，然后重新打开游戏");
            jni_all_files_settings(a);
            return 0;
        }
        if (data_dir_valid(baked)) {   // where the port put the pack
            snprintf(g_data_dir, sizeof g_data_dir, "%s", baked);
            data_dir_save(a, baked);
            return 1;
        }
    }
    // the older layout: the pack in the app's own external folder (where the porter's copy step put it) is the
    // app's own directory: it needs no permission, and the games that were ported before keep working
    if (a->externalDataPath && data_dir_valid(a->externalDataPath)) {
        snprintf(g_data_dir, sizeof g_data_dir, "%s", a->externalDataPath);
        return 1;
    }
    if (!jni_all_files(a)) {   // the shared storage needs the all-files access; the player gives it once
        jni_toast(a, "请允许存储访问，然后重新打开游戏");
        jni_all_files_settings(a);
        return 0;
    }
    if (!g_prompt_up && !jni_legacy_folder_ui(a, baked)) {   // old APKs without Java UI
        jni_toast(a, "数据包不在它应该在的地方，请填上它的文件夹");
        jni_path_prompt(a, baked);
        pthread_t w; if (!pthread_create(&w, NULL, data_poll, a)) pthread_detach(w);
    }
    return 0;
}

static void on_resume(ANativeActivity *a) {
    if (g_quit) { act_finish(a); return; }
    g_display_resumed = 1;
    refresh_menu_display(a);
    if (!g_host_up) {   // the player is coming back from the settings
        if (!data_setup(a)) return;
        host_start(a);
        return;
    }
    go_foreground();
}
static void on_destroy(ANativeActivity *a) { (void)a; display_stop(); _exit(0); }   // one game per process

// ---- input ----
static pthread_mutex_t g_input_queue_mu = PTHREAD_MUTEX_INITIALIZER;
static AInputQueue *g_queue;
static ALooper *g_ilooper;
static uint64_t g_queue_generation;
static uint64_t g_btn; static float g_ax[8]; static int g_pad_used;   // lx ly rx ry lt rt hatx haty
static uint64_t key_bit(int32_t k) {   // Nintendo layout by position: the bottom face button is B, the right one A (as the iOS front end maps)
    switch (k) {
    case AKEYCODE_BUTTON_A: return DM_BTN_B; case AKEYCODE_BUTTON_B: return DM_BTN_A; case AKEYCODE_BUTTON_X: return DM_BTN_Y; case AKEYCODE_BUTTON_Y: return DM_BTN_X;
    case AKEYCODE_BUTTON_L1: return DM_BTN_L; case AKEYCODE_BUTTON_R1: return DM_BTN_R; case AKEYCODE_BUTTON_L2: return DM_BTN_ZL; case AKEYCODE_BUTTON_R2: return DM_BTN_ZR;
    case AKEYCODE_BUTTON_THUMBL: return DM_BTN_LS; case AKEYCODE_BUTTON_THUMBR: return DM_BTN_RS; case AKEYCODE_BUTTON_START: return DM_BTN_PLUS; case AKEYCODE_BUTTON_SELECT: return DM_BTN_MINUS;
    case AKEYCODE_DPAD_UP: return DM_BTN_UP; case AKEYCODE_DPAD_DOWN: return DM_BTN_DOWN; case AKEYCODE_DPAD_LEFT: return DM_BTN_LEFT; case AKEYCODE_DPAD_RIGHT: return DM_BTN_RIGHT;
    default: return 0;
    }
}
static int32_t axis(float v) { if (v > -0.12f && v < 0.12f) return 0; return (int32_t)(v * DM_STICK_MAX); }
static uint64_t g_shake_btn;   // DM_BTN_SHAKE while the device is being shaken (below); input thread only
static void pad_publish(void) {
    uint64_t b = g_btn | g_shake_btn;
    if (g_ax[4] > 0.5f) b |= DM_BTN_ZL; if (g_ax[5] > 0.5f) b |= DM_BTN_ZR;
    if (g_ax[6] < -0.5f) b |= DM_BTN_LEFT; if (g_ax[6] > 0.5f) b |= DM_BTN_RIGHT; if (g_ax[7] < -0.5f) b |= DM_BTN_UP; if (g_ax[7] > 0.5f) b |= DM_BTN_DOWN;
    dm_pad_set(b, axis(g_ax[0]), -axis(g_ax[1]), axis(g_ax[2]), -axis(g_ax[3]));   // Android's y grows downward, the Switch's upward
}
// ---- the on-screen gamepad (overlay_layout.h): a pointer that goes down on a control keeps it until it lifts; every other pointer is the game's touch screen ----
static _Atomic int g_overlay = 1;   // shown until a physical controller is used, again at the next touch (when the player has it on)
static _Atomic int g_pads;          // controllers in use hide the pad, leaving the phone's menu button available
static _Atomic int g_pad_in = -1;   // the device that last sent a controller's input (handle_event), which pad_watch then counts
static _Atomic int g_knob[2][2];    // the sticks' knob offsets, in 1/10000 of the stick radius
static _Atomic int64_t g_press_t[16], g_menu_t, g_stick_t[2];   // when each overlay button (by DM_BTN_* bit), the menu button and each stick went down, 0 = not held
static uint64_t g_touch_btn;        // the overlay buttons held, as of the last touch event
static _Atomic int g_pad_app;   // the player's app-side pad (android-virtual-pad): the host stops DRAWING the overlay (present_one), the hit test below asks the app (g_pad_layer)
static _Atomic int g_pad_layer = 1;   // the app draws that layer now (the gamepad and the menu button are one layer): 0 → nothing answers a touch
static int64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; }
static int pad_input_visible(void) { return atomic_load(&g_set_overlay) && atomic_load(&g_overlay) ? 1 : 2; }   // the desktop host's own switches: the gamepad is on, or only the menu button is
// A DeX window can move independently of the connected displays. Keep the
// floating button separate from the modal panel, pad preference and FPS HUD.
static _Atomic int g_menu_display;
int dm_overlay_menu_visible(void) { return atomic_load(&g_menu_display) == 0 || atomic_load(&g_edit); }
int dm_overlay_visible(void) {
    if (atomic_load(&g_pad_app)) return 0;
    int mode = pad_input_visible();
    return mode == 2 && !dm_overlay_menu_visible() ? 0 : mode;
}
void dm_pad_layer_set(int drawn) { atomic_store(&g_pad_layer, drawn != 0); }   // the app's answer (jni_android.h): the layer is drawn, or it is not
static int g_dpi;   // the display's density (AConfiguration), 0 = unknown
int dm_overlay_layout(void) {   // the phone's layout in a window at least OV_PHONE_ASPECT wide for its height (overlay_layout.h)
    static int last_w = -1, last_h = -1, phone;
    ANativeWindow *w = dm_front_window(); int ww = w ? ANativeWindow_getWidth(w) : 0, wh = w ? ANativeWindow_getHeight(w) : 0;
    if (ww != last_w || wh != last_h) { last_w = ww; last_h = wh; phone = wh > 0 && (float)ww / (float)wh >= OV_PHONE_ASPECT;
        if (wh > 0) LOG("[overlay] window %dx%d: the %s layout", ww, wh, phone ? "phone" : "tablet"); }
    return phone;
}
int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s) {   // (the editor's own while it is open)
    if (layout < 0 || layout > 1 || ctl < 0 || ctl >= OV_N) return 0;
    _Atomic int *c = g_cust[atomic_load(&g_edit) ? 1 : 0][layout][ctl]; int cx = atomic_load(&c[0]), cy = atomic_load(&c[1]), z = atomic_load(&c[2]);
    *s = z ? z / 1000.0f : 1;
    if (!cx || !cy) return 0;
    *x = (cx - 1) / 10000.0f; *y = (cy - 1) / 10000.0f; return 1;
}
int dm_overlay_custom_ver(void) { return atomic_load(&g_cust_ver); }
float dm_overlay_opacity(void) { return atomic_load(&g_set_opacity) / 100.0f; }
static void cust_place(int set, int l, int i, float x, float y) { atomic_store(&g_cust[set][l][i][0], 1 + (int)lroundf(x * 10000)); atomic_store(&g_cust[set][l][i][1], 1 + (int)lroundf(y * 10000)); }
int64_t dm_overlay_pressed(int ctl, uint64_t bit) {
    if (ctl < 0 || ctl >= OV_N) return 0;
    if (OV_CTLS[ctl].kind == OV_MENU) return atomic_load(&g_menu_t);
    if (OV_CTLS[ctl].kind == OV_STICK_L || OV_CTLS[ctl].kind == OV_STICK_R) return atomic_load(&g_stick_t[OV_CTLS[ctl].kind == OV_STICK_R]);
    if (OV_CTLS[ctl].kind == OV_BUTTON) bit = OV_CTLS[ctl].btn;
    return bit && bit < 1u << 16 ? atomic_load(&g_press_t[__builtin_ctzll(bit)]) : 0;
}
float dm_overlay_scale(void) {
    static int last_w = -1, last_h = -1; static float s = 1;
    ANativeWindow *w = dm_front_window(); int ww = w ? ANativeWindow_getWidth(w) : 0, h = w ? ANativeWindow_getHeight(w) : 0;
    if (h != last_h || ww != last_w) { last_w = ww; last_h = h; s = 1;   // (the width picks the layout, whose buttons are sized for its form factor)
        float face = 0.1f; const ov_ctl *L = OV_CTLS; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_A) face = L[i].w;   // A's width, in window heights
        if (h > 0 && g_dpi > 0 && g_dpi < 0xfffe) { float mm = face * (float)h / (float)g_dpi * 25.4f; s = OV_MIN_MM / mm; if (s < 1) s = 1; if (s > 1.45f) s = 1.45f; }   // (more and the face buttons touch)
        LOG("[overlay] window %dx%d, density %d dpi: face buttons %.1f mm, controls x%.2f", ww, h, g_dpi, h > 0 && g_dpi > 0 && g_dpi < 0xfffe ? face * h / g_dpi * 25.4f : 0, s); }
    return s;
}
void dm_overlay_knob(int stick, float *dx, float *dy) { *dx = atomic_load(&g_knob[stick][0]) / 10000.0f; *dy = atomic_load(&g_knob[stick][1]) / 10000.0f; }
static int g_ptr_ctl[32];   // pointer id → control index + 1 (0 = the touch screen)
// who answers a touch (overlay_layout.h's rule): the editor picks among every control; in the player the app's layer decides; the desktop host's own switches
static int answer_mode(void) { return ov_answer(atomic_load(&g_edit), g_pad_app, atomic_load(&g_pad_layer), pad_input_visible() == 1); }
static int ctl_at(float x, float y, float W, float H) {   // the control under (x, y) in pixels, -1 if none (in the layout editor: every control, shown or not)
    int best = -1, mode = answer_mode(); float bd = 1e9f;
    if (mode == OV_ANSWER_NONE) return -1;   // the layer is hidden: every touch is the game's
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &OV_CTLS[i]; if (mode == OV_ANSWER_MENU && c->kind != OV_MENU) continue;   // the gamepad is hidden: only the menu button answers
        if (c->kind == OV_MENU && !dm_overlay_menu_visible()) continue;
        float b[4]; ov_box(c, W, H, b);
        float d = ov_sdf(c, b, x - b[0], y - b[1]), reach = ov_reach(c, b, H), m = fminf(b[2], b[3]);
        if (d < reach && (d + m) / (m + reach) < bd) { bd = (d + m) / (m + reach); best = i; }   // between two, the one the touch is deeper into, for its size
    }
    return best;
}
// dragging the menu button: the pointer holding it, whether it has moved past OV_DRAG_SLOP, where it went down and the finger's offset from the button's centre
static struct { int id, moved; float x0, y0, gx, gy; } g_drag = {-1};
static void menu_grab(int id, const ov_ctl *m, float x, float y, float W, float H) {
    float b[4]; ov_box(m, W, H, b);
    g_drag.id = id; g_drag.moved = 0; g_drag.x0 = x; g_drag.y0 = y; g_drag.gx = b[0] - x; g_drag.gy = b[1] - y;
}
static void menu_drag(const ov_ctl *m, float x, float y, float W, float H) {   // the button follows the finger once it has moved, kept whole on the screen
    if (!g_drag.moved && hypotf(x - g_drag.x0, y - g_drag.y0) < OV_DRAG_SLOP * H) return;
    g_drag.moved = 1;
    float b[4]; ov_box(m, W, H, b);
    float px = ov_drag_pos(x + g_drag.gx, b[2], W, 0), py = ov_drag_pos(y + g_drag.gy, b[3], H, 0); int l, i = ov_index(m, &l);
    cust_place(0, l, i, px / W, py / H); atomic_fetch_add(&g_cust_ver, 1);
}

// The Activity looper is the sole writer. Readers on the presentation and
// replay threads never call JNI, wait for a lock or spin on a preempted writer.
// Atomics keep even a discarded, overlapping sample free of data races.
static struct {
    _Atomic uint64_t revision, refresh_ns, sampled_ns;
    _Atomic int display_id, mode_id, arr;
} g_display = {.display_id = -1, .mode_id = -1, .arr = -1};
static const dm_display_info display_unknown = {.display_id = -1, .mode_id = -1, .arr = -1};
#define DISPLAY_EXPIRY_NS UINT64_C(3500000000)

static void display_publish(dm_display_info d) {
    uint64_t now = d.valid ? (uint64_t)mono_ns() : 0;
    if (d.display_id == g_display.display_id && d.mode_id == g_display.mode_id &&
        d.arr == g_display.arr && d.refresh_ns == g_display.refresh_ns &&
        now - g_display.sampled_ns <= DISPLAY_EXPIRY_NS) {
        g_display.sampled_ns = now;
        return;
    }
    ++g_display.revision;
    g_display.display_id = d.display_id;
    g_display.mode_id = d.mode_id;
    g_display.refresh_ns = d.refresh_ns;
    g_display.arr = d.arr;
    g_display.sampled_ns = now;
    ++g_display.revision;
}
dm_display_info dm_front_display_info(void) {
    for (int i = 0; i < 3; ++i) {
        uint64_t rev = g_display.revision;
        if (rev & 1) continue;
        dm_display_info d = {.generation = rev, .display_id = g_display.display_id,
                             .mode_id = g_display.mode_id, .arr = g_display.arr,
                             .refresh_ns = g_display.refresh_ns};
        uint64_t sampled = g_display.sampled_ns;
        if (g_display.revision != rev) continue;
        if (d.refresh_ns && (uint64_t)mono_ns() - sampled > DISPLAY_EXPIRY_NS) {
            d = display_unknown;
            d.generation = rev + 1;
        }
        d.valid = d.refresh_ns != 0;
        return d;
    }
    return display_unknown;
}

// A display can change mode without any NativeWindow callback. Sample once
// a second on the Activity looper, even when only the external mode changes.
// The callback never retains an Activity pointer or JNIEnv across lifetimes.
static int g_display_timer = -1;
static void display_stop(void) {
    if (g_display_timer >= 0) {
        int fd = g_display_timer;
        g_display_timer = -1;
        ALooper_removeFd(ALooper_forThread(), fd);
        close(fd);
    }
    display_publish(display_unknown);
}
static int display_tick(int fd, int events, void *data) {
    (void)data;
    if (fd != g_display_timer) return 0;
    if (events & ALOOPER_EVENT_INPUT) {
        uint64_t count;
        ssize_t result = read(fd, &count, sizeof count);
        if (result < 0 && (errno == EAGAIN || errno == EINTR)) return 1;
        if (result == sizeof count) {
            if (g_display_resumed && g_display_window && g_act) refresh_menu_display(g_act);
            return 1;
        }
    }
    display_stop();
    return 0;
}
static void display_watch(void) {
    if (g_display_timer >= 0) return;
    ALooper *loop = ALooper_forThread();
    if (!loop) return;
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (fd < 0) return;
    const struct itimerspec every = {.it_interval.tv_sec = 1, .it_value.tv_sec = 1};
    if (timerfd_settime(fd, 0, &every, NULL) ||
        ALooper_addFd(loop, fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, display_tick, NULL) != 1) {
        close(fd);
        return;
    }
    g_display_timer = fd;
}

static jmethodID display_method(JNIEnv *e, jobject obj, const char *name, const char *sig) {
    if ((*e)->ExceptionCheck(e) || !obj) return NULL;
    jclass cls = (*e)->GetObjectClass(e, obj);
    return cls && !(*e)->ExceptionCheck(e) ? (*e)->GetMethodID(e, cls, name, sig) : NULL;
}
static dm_display_info display_sample(ANativeActivity *a, int *menu_id) {
    // WindowManager reports this Activity's own route on API 29 and up.
    // Keep the last menu visibility across a transient detach, but never
    // reuse old display timing after a failed lookup.
    dm_display_info d = display_unknown;
    JNIEnv *e = a->env;
    if ((*e)->ExceptionCheck(e)) return d;
    if ((*e)->PushLocalFrame(e, 16) < 0) { (*e)->ExceptionClear(e); return d; }
    jmethodID get = display_method(e, a->clazz, "getWindowManager", "()Landroid/view/WindowManager;");
    jobject manager = get ? (*e)->CallObjectMethod(e, a->clazz, get) : NULL;
    get = display_method(e, manager, "getDefaultDisplay", "()Landroid/view/Display;");
    jobject display = get ? (*e)->CallObjectMethod(e, manager, get) : NULL;
    get = display_method(e, display, "isValid", "()Z");
    if (!get || !(*e)->CallBooleanMethod(e, display, get) || (*e)->ExceptionCheck(e)) goto done;
    get = display_method(e, display, "getDisplayId", "()I");
    jint id = get ? (*e)->CallIntMethod(e, display, get) : -1;
    if ((*e)->ExceptionCheck(e) || id < 0) goto done;
    *menu_id = id;
    if (!g_display_resumed || !g_display_window) goto done;
    get = display_method(e, display, "getMode", "()Landroid/view/Display$Mode;");
    jobject mode = get ? (*e)->CallObjectMethod(e, display, get) : NULL;
    get = display_method(e, mode, "getModeId", "()I");
    jint mode_id = get ? (*e)->CallIntMethod(e, mode, get) : -1;
    if ((*e)->ExceptionCheck(e) || mode_id < 0) goto done;
    get = display_method(e, mode, "getRefreshRate", "()F");
    double hz = get ? (*e)->CallFloatMethod(e, mode, get) : 0;
    if ((*e)->ExceptionCheck(e) || !isfinite(hz) || hz < 1 || hz >= 1000) goto done;
    d = (dm_display_info){.valid = 1, .display_id = id, .mode_id = mode_id,
                          .refresh_ns = (uint64_t)(1e9 / hz + 0.5), .arr = -1};
    if (a->sdkVersion >= 36) {
        get = display_method(e, display, "hasArrSupport", "()Z");
        if (get) {
            int arr = (*e)->CallBooleanMethod(e, display, get);
            if (!(*e)->ExceptionCheck(e)) d.arr = !!arr;
        }
    }
done:
    if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
    (*e)->PopLocalFrame(e, NULL);
    return d;
}
static void refresh_menu_display(ANativeActivity *a) {
    if (g_display_resumed && g_display_window) display_watch();
    int id = -1;
    display_publish(display_sample(a, &id));
    if (id >= 0 && atomic_exchange(&g_menu_display, id) != id) {
        // A DeX move can reuse the window. Reissue the rate vote on its new route.
        pthread_mutex_lock(&g_win_mu);
        ++g_rate_window_generation;
        pthread_mutex_unlock(&g_win_mu);
        atomic_store(&g_menu_t, 0);
        if (atomic_load(&g_running)) dm_overlay_redraw();
        LOG("[overlay] window display %d, menu button %s", id, id ? "hidden (Ctrl+M)" : "visible");
    }
}

// ---- controllers attached: InputDevice's list, read once a second through JNI (a code-less NativeActivity has no InputManager listener). A device counts
// when it is a gamepad or a joystick and not virtual (the tablet's own keys, touch screen and pen are neither), and once it has sent input: Xiaomi phones
// keep a system device "uinput-xiaomi" attached for good that says it is a gamepad and sends nothing, which hid the gamepad and its menu button (issue #22).
// While one is active, the phone still shows its menu button. Its keys open the menu (Back, Mode, Menu: handle_event). When the
// last one goes, the gamepad comes back ----
static int jx(JNIEnv *E) { if (!(*E)->ExceptionCheck(E)) return 0; (*E)->ExceptionClear(E); return 1; }
static void *pad_watch(void *a) {
    JavaVM *vm = a; JNIEnv *E; crash_thread_init(); pthread_setname_np(pthread_self(), "padwatch");
    if ((*vm)->AttachCurrentThread(vm, &E, NULL) != JNI_OK) { LOG("[RED] [input] cannot attach to the Java VM: attached controllers are not watched"); return NULL; }
    jclass cID = (*E)->FindClass(E, "android/view/InputDevice");
    jmethodID mIds = cID ? (*E)->GetStaticMethodID(E, cID, "getDeviceIds", "()[I") : NULL, mGet = cID ? (*E)->GetStaticMethodID(E, cID, "getDevice", "(I)Landroid/view/InputDevice;") : NULL;
    jmethodID mSrc = cID ? (*E)->GetMethodID(E, cID, "getSources", "()I") : NULL, mVirt = cID ? (*E)->GetMethodID(E, cID, "isVirtual", "()Z") : NULL;
    jmethodID mName = cID ? (*E)->GetMethodID(E, cID, "getName", "()Ljava/lang/String;") : NULL;
    jmethodID mVen = cID ? (*E)->GetMethodID(E, cID, "getVendorId", "()I") : NULL, mProd = cID ? (*E)->GetMethodID(E, cID, "getProductId", "()I") : NULL;
    if (jx(E) || !mIds || !mGet || !mSrc || !mVirt || !mName || !mVen || !mProd) { LOG("[RED] [input] InputDevice methods missing: attached controllers are not watched"); return NULL; }
    int prev[16], used[16], np = 0;
    for (;;) {
        int ids[16], on[16], n = 0, nu = 0, in = atomic_load(&g_pad_in);
        jintArray arr = (*E)->CallStaticObjectMethod(E, cID, mIds);
        if (!jx(E) && arr) {
            jsize len = (*E)->GetArrayLength(E, arr); jint *v = (*E)->GetIntArrayElements(E, arr, NULL);
            for (jsize i = 0; v && i < len && n < 16; i++) {
                jobject d = (*E)->CallStaticObjectMethod(E, cID, mGet, v[i]); if (jx(E) || !d) continue;
                jint src = (*E)->CallIntMethod(E, d, mSrc); jboolean virt = (*E)->CallBooleanMethod(E, d, mVirt);
                if (!jx(E) && !virt && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK)) {
                    int known = 0, was = 0; for (int k = 0; k < np; k++) if (prev[k] == v[i]) { known = 1; was = used[k]; }
                    ids[n] = v[i]; on[n] = was || v[i] == in; nu += on[n];
                    if (!known) {
                        jstring s = (*E)->CallObjectMethod(E, d, mName); const char *nm = !jx(E) && s ? (*E)->GetStringUTFChars(E, s, NULL) : NULL;
                        jint ven = (*E)->CallIntMethod(E, d, mVen), prod = (*E)->CallIntMethod(E, d, mProd); jx(E);
                        LOG("[input] controller attached: %s (device %d, sources 0x%x, %04x:%04x): the gamepad is hidden once it is used", nm ? nm : "?", v[i], src, ven, prod);
                        if (nm) (*E)->ReleaseStringUTFChars(E, s, nm);
                        if (s) (*E)->DeleteLocalRef(E, s);
                    }
                    if (on[n] && !was) LOG("[input] controller in use (device %d): the gamepad is hidden", v[i]);
                    n++;
                }
                (*E)->DeleteLocalRef(E, d);
            }
            if (v) (*E)->ReleaseIntArrayElements(E, arr, v, JNI_ABORT);
            (*E)->DeleteLocalRef(E, arr);
        }
        for (int k = 0; k < np; k++) { int still = 0; for (int i = 0; i < n; i++) still |= ids[i] == prev[k]; if (!still) LOG("[input] controller detached (device %d)", prev[k]); }
        if (atomic_exchange(&g_pads, nu) && !nu) {   // the last one went: the gamepad again, and the device's motor for rumble
            atomic_store(&g_overlay, 1); dm_haptics_android_device_player(0, -1);
            LOG("[input] no controller in use: the gamepad is shown");
        }
        memcpy(prev, ids, sizeof ids); memcpy(used, on, sizeof on); np = n;
        sleep(1);
    }
    return NULL;
}

// ---- the pause menu: the game is held while it is open; touches and a controller's keys go to it. Two tabs (overlay_layout.h OVM_TAB_ITEMS): the gamepad's
// settings (shown, opacity, the layout editor, rumble) and the game's (the frame rate counter, the mode, exporting and importing the save); Resume under them ----
static _Atomic int g_menu_cfg_ver;
static _Atomic int g_menu_scroll;
int dm_menu_scroll_units(void) { return atomic_load(&g_menu_scroll); }
static float g_menu_down_x, g_menu_down_y, g_menu_down_w, g_menu_down_h;
static int g_menu_down_scroll, g_menu_gesture, g_menu_down_page;
static void menu_scroll_set(int page, int scroll) {
    scroll=ov_settings_clamp(page,scroll);
    if(atomic_exchange(&g_menu_scroll,scroll)!=scroll) { atomic_fetch_add(&g_menu_cfg_ver,1); dm_overlay_redraw(); }
}
static _Atomic int g_menu_hi = -1, g_menu_tab;   // the highlighted row (a controller's selection, or the row a finger is on), -1 none; the open tab
static int g_menu_ptr = -1, g_menu_row = -2;   // the pointer pressing in the menu, and the row it went down on (-3 the menu button)
static _Atomic int g_tx_ver;   // the text entry's edit count: the panel is drawn again when it changes
static _Atomic int g_ed_st;    // the layout editor's state for dm_menu_state (overlay_layout.h OVE_ST)
static _Atomic int g_sp_on, g_sp_hi = -1, g_sp_ver;   // the save picker (below): open, its highlighted row, its edit count
static _Atomic int g_sv_st, g_sv_n;                   // Export save: its outcome (overlay_layout.h OVX_*), the exports made
// Diagnostics have no per-frame overhead until the player arms a one-shot scene
// capture. The switch arms all capture instrumentation for the next gameplay frame.
static _Atomic int g_diag_status, g_diag_ver, g_diag_flags_page;
static _Atomic int g_diag_level=CAPTURE_SCALING,g_diag_delay;
static _Atomic unsigned g_radv_pending, g_radv_applied;
_Static_assert(OVM_FLAG_BC4_BC3 - OVM_FLAG_BC7_SRGB + 4 == RADV_TEST_COUNT - 1, "RADV menu flag count");
const char *dm_vk_driver_status(void);
enum { DIAG_IDLE, DIAG_ARMED, DIAG_EXPORTING, DIAG_EXPORTED, DIAG_FAILED, DIAG_STOPPED };
static void diag_changed(void) { atomic_fetch_add_explicit(&g_diag_ver, 1, memory_order_relaxed); dm_overlay_redraw(); }
static int menu_active_tab(void) {
    int sub = atomic_load(&g_diag_flags_page);
    return sub == 4 ? OVM_BC_PAGE : sub == 3 ? OVM_OUTPUT_PAGE : sub == 2 ? OVM_FLAGS_PAGE : sub == 1 ? OVM_DIAG_TAB : atomic_load(&g_menu_tab);
}
// Reference knob defaults for the official v1.9.0 source, not detected driver
// capabilities. These inputs are recorded before driver creation; no changes
// are applied by this reporter. The persisted test-mask ABI is untouched.
static const char *const radv_reference_defaults[RADV_TEST_COUNT]={
    [RADV_TEST_DLC]="0",[RADV_TEST_DCC]="1",[RADV_TEST_BC]="0",
    [RADV_TEST_HIZ]="unset",[RADV_TEST_BC7_SRGB]="0",[RADV_TEST_BC_SNORM]="0",
    [RADV_TEST_BC5_ALIAS]="1",[RADV_TEST_BC1_CPU]="runtime-only",
    [RADV_TEST_BC2_CPU]="runtime-only",[RADV_TEST_BC3_CPU]="runtime-only",
    [RADV_TEST_BC4_CPU]="runtime-only",[RADV_TEST_BC5_CPU]="runtime-only",
    [RADV_TEST_BC6H_CPU]="runtime-only",[RADV_TEST_BC7_CPU]="runtime-only",
    [RADV_TEST_BC4_BC3]="0",
};
static const struct { const char *env,*property,*reference_default; } radv_extra_inputs[]={
    {"RADV_XCLIPSE_TFQ","debug.radv_xclipse_tfq","1"},
    {"RADV_XCLIPSE_BC7_ALIAS","debug.radv_xclipse_bc7_alias","1"},
    {"RADV_XCLIPSE_DCC_SMALL","debug.radv_xclipse_dcc_small","1"},
};
enum { RADV_EXTRA_COUNT=sizeof radv_extra_inputs/sizeof radv_extra_inputs[0] };
static pthread_mutex_t g_radv_startup_mu=PTHREAD_MUTEX_INITIALIZER;
static radv_config_value g_radv_startup[RADV_TEST_COUNT+RADV_EXTRA_COUNT];
static int g_radv_startup_valid,g_radv_startup_filename_match;
static void radv_read_startup_input(radv_config_value *out,const char *env,const char *property) {
    char prop[PROP_VALUE_MAX]={0};
    const char *value=getenv(env);
    if((!value||!*value)&&property) __system_property_get(property,prop);
    radv_config_read(out,value,prop);
}
static void radv_startup_inputs_take(void) {
    pthread_mutex_lock(&g_radv_startup_mu);
    g_radv_startup_filename_match=radv_test_driver(getenv("DM_VK_DRIVER"));
    for(unsigned i=0;i<RADV_TEST_COUNT;i++)
        radv_read_startup_input(&g_radv_startup[i],radv_test_flags[i].env,radv_test_flags[i].property);
    for(unsigned i=0;i<RADV_EXTRA_COUNT;i++)
        radv_read_startup_input(&g_radv_startup[RADV_TEST_COUNT+i],radv_extra_inputs[i].env,radv_extra_inputs[i].property);
    g_radv_startup_valid=1;
    pthread_mutex_unlock(&g_radv_startup_mu);
}
static void radv_startup_inputs_report(FILE *file) {
    radv_config_value snapshot[RADV_TEST_COUNT+RADV_EXTRA_COUNT];
    pthread_mutex_lock(&g_radv_startup_mu);
    int valid=g_radv_startup_valid,filename_match=g_radv_startup_filename_match;
    if(valid) memcpy(snapshot,g_radv_startup,sizeof snapshot);
    pthread_mutex_unlock(&g_radv_startup_mu);
    fprintf(file,"radv_startup_inputs_available=%d\nradv_startup_radv_filename_match=%d\n",valid,filename_match);
    if(!valid) return;
    for(unsigned i=0;i<RADV_TEST_COUNT;i++)
        radv_config_write(file,radv_test_flags[i].env,radv_reference_defaults[i]?radv_reference_defaults[i]:"unknown",&snapshot[i]);
    for(unsigned i=0;i<RADV_EXTRA_COUNT;i++)
        radv_config_write(file,radv_extra_inputs[i].env,radv_extra_inputs[i].reference_default,&snapshot[RADV_TEST_COUNT+i]);
}
static void radv_test_report(FILE *file) {
    radv_startup_inputs_report(file);
    fprintf(file, "radv_test_mask_applied=%u\nradv_test_mask_staged=%u\n",
            atomic_load(&g_radv_applied), atomic_load(&g_radv_pending));
    for (unsigned i = 0; i < RADV_TEST_COUNT; i++) {
        char property[PROP_VALUE_MAX] = {0};
        const char *value = getenv(radv_test_flags[i].env);
        if (!value || !*value) {
            if (radv_test_flags[i].property) __system_property_get(radv_test_flags[i].property, property);
            value = property[0] ? property : "(driver default)";
        }
        fprintf(file, "%s=%s\n", radv_test_flags[i].env, value);
    }
}
void dm_menu_radv_note(int index, char *out, int cap) {
    if (index < 0 || index >= RADV_TEST_COUNT) { if (cap > 0) *out = 0; return; }
    unsigned bit = 1u << index;
    unsigned pending = atomic_load(&g_radv_pending) & bit;
    unsigned active = atomic_load(&g_radv_applied) & bit;
    const char *value = !radv_test_driver(dm_vk_driver_status()) ? "RADV only" :
        pending != active ? (pending ? "Test on restart" : "Default on restart") :
        active ? "Test active" : "Use defaults";
    snprintf(out, (size_t)cap, "%s", value);
}
static int diag_controls_locked(void) {
    return vk_pass_dump_user_active() || atomic_load(&g_diag_status)==DIAG_EXPORTING;
}
void dm_menu_diag_option(int delay,char *out,int cap) {
    if(cap<=0)return;
    if(delay)snprintf(out,(size_t)cap,"%s",atomic_load(&g_diag_delay)?"120 frames":"None");
    else snprintf(out,(size_t)cap,"%s%s",capture_level_name(atomic_load(&g_diag_level)),
        diag_controls_locked()?" (locked)":"");
}
static void diag_option_step(int delay,int direction) {
    if(diag_controls_locked())return;
    if(delay)atomic_store(&g_diag_delay,atomic_load(&g_diag_delay)?0:120);
    else atomic_store(&g_diag_level,capture_level_step(atomic_load(&g_diag_level),direction));
    diag_changed();
}
void dm_menu_diag_note(char *out, int cap) {
    if (cap <= 0) return;
    int status = atomic_load(&g_diag_status);
    int mode = vk_pass_dump_user_active();
    const char *name = status == DIAG_ARMED ? (mode == CAPTURE_SNAPSHOTS ? "Recording GPU snapshots" :
                       mode == CAPTURE_DETAILED ? "Recording detailed" : mode == CAPTURE_SCALING ? "Recording performance" : "Capture stopped") :
                       status == DIAG_EXPORTING ? "Export in progress" :
                       status == DIAG_EXPORTED ? "ZIP saved" :
                       status == DIAG_STOPPED ? "Capture stopped" :
                       status == DIAG_FAILED ? "Export failed" : "Logs available";
    if (status == DIAG_IDLE) {
        // The report manifest is written after the GPU fence completes; the
        // older pass_00.ppm could belong to a previous run.
        char path[620], row[256];
        snprintf(path, sizeof path, "%s/surface_usage.tsv", g_root);
        FILE *m = fopen(path, "r");
        int have = m && fgets(row, sizeof row, m) && fgets(row, sizeof row, m);
        if (m) fclose(m);
        if (have) name = "Capture available";
    }
    snprintf(out, (size_t)cap, "%s", name);
}

int dm_menu_state(void) {
    if (atomic_load(&g_tx_on)) return 1 << 16 | (atomic_load(&g_tx_ver) & 0xffff);   // the text entry's panel (gfx_vk_present.c ov_text_panel)
    if (!atomic_load(&g_menu)) return -1;
    if (atomic_load(&g_edit)) return OVE_ST | atomic_load(&g_ed_st);
    if (atomic_load(&g_sp_on)) return OVS_ST | (atomic_load(&g_sp_hi) + 1) << 4 | (atomic_load(&g_sp_ver) & 255) << 20;
    int sub = atomic_load(&g_diag_flags_page);
    return atomic_load(&g_set_overlay) | atomic_load(&g_set_rumble) << 1 | (dm_opmode() != 0) << 2 |
           atomic_load(&g_set_fps) << 3 | (atomic_load(&g_menu_hi) + 1) << 4 |
           atomic_load(&g_set_opacity) << 9 |
           atomic_load(&g_set_fg) << 19 | atomic_load(&g_sv_st) << 20 |
           ((atomic_load(&g_sv_n) + atomic_load(&g_menu_cfg_ver) + atomic_load(&g_diag_ver)) & 3) << 24 |
           (sub == 1 || sub == 2 ? OVM_DIAG_STATE : 0) | (sub == 2 ? OVM_FLAGS_STATE : 0) |
           (sub == 3 ? OVM_OUTPUT_STATE : sub == 4 ? OVM_BC_PAGE_STATE : 0) |
           atomic_load(&g_menu_tab) << 29;
}
int dm_vivid_enabled(void) { return atomic_load(&g_set_vivid); }
int dm_spatial_mode(void) { return atomic_load(&g_set_upscaler); }
int dm_rcas_enabled(void) { return atomic_load(&g_set_rcas) > 0; }
int dm_rcas_saved_strength(void) { return atomic_load(&g_set_fsr_sharp); }
int dm_fsr_sharpness(void) { return dm_rcas_enabled() ? dm_rcas_saved_strength() : 0; }
int dm_recon_output_height(void) { return atomic_load(&g_set_output_height); }
static void menu_output_step(int direction, int custom) {
    int current = dm_recon_output_height();
    atomic_store(&g_set_output_height, custom ? dm_recon_custom_step(current, direction) :
                                                dm_recon_output_step(current, direction));
    atomic_fetch_add(&g_menu_cfg_ver, 1);
    settings_save();
    dm_overlay_redraw();
}
int dm_overlay_fps(void) { return atomic_load(&g_set_fps) && !atomic_load(&g_menu); }   // gfx_vk_present.c draws the counter (not while the menu holds the game)
static void menu_open(int hi) {
    if (!atomic_load(&g_running) || atomic_exchange(&g_menu, 1)) return;
    atomic_store(&g_menu_hi, hi); g_menu_ptr = -1;
    menu_scroll_set(menu_active_tab(), ov_settings_reveal(menu_active_tab(),0,hi));
    dm_app_notice(DM_NOTICE_PANEL);   // the app: its drawer steps aside (the panel is drawn under it otherwise)
    if (atomic_load(&g_sv_st) != OVX_BUSY) atomic_store(&g_sv_st, OVX_IDLE);   // the last export's note goes (one still copying stays)
    dm_input_set(0, 0, 0, 0, 0); dm_touch_set(NULL, 0); g_touch_btn = 0;   // nothing stays pressed in the game
    for (int i = 0; i < 16; i++) atomic_store(&g_press_t[i], 0);
    for (int s = 0; s < 2; s++) { atomic_store(&g_stick_t[s], 0); for (int a = 0; a < 2; a++) atomic_store(&g_knob[s][a], 0); }
    if (g_pad_used) { g_btn = 0; memset(g_ax, 0, sizeof g_ax); pad_publish(); }
    for (int i = 0; i < 32; i++) g_ptr_ctl[i] = 0;
    dm_haptics_suspend(4, 1);   // (bits 1 and 2 are the iOS front end's reasons)
    hold_sync();
    atomic_fetch_add(&g_menu_cfg_ver, 1);   // Refresh cached panel readouts after gameplay, including recorded scale.
    dm_overlay_redraw();
    LOG("[menu] opened: the game is paused");
}
static void ed_cancel(void); static void sp_back(void);
static void menu_close(void) {
    if (atomic_load(&g_edit)) { ed_cancel(); return; }   // the editor first: its changes are kept or thrown away before the game goes on
    if (atomic_load(&g_sp_on)) { sp_back(); return; }    // the save picker: back a step
    if (!atomic_exchange(&g_menu, 0)) return;
    g_menu_ptr = -1; atomic_store(&g_menu_t, 0);
    hold_sync(); dm_haptics_suspend(4, 0); dm_overlay_redraw();
    LOG("[menu] closed: the game goes on (gamepad %s, opacity %d%%, rumble %s, frame rate %s, %s)", atomic_load(&g_set_overlay) ? "on" : "off", atomic_load(&g_set_opacity),
        atomic_load(&g_set_rumble) ? "on" : "off", atomic_load(&g_set_fps) ? "shown" : "hidden", dm_opmode() ? "docked" : "handheld");
}
static void menu_display_pacing_step(int direction) {
    int next = (dm_menu_display_pacing() + (direction < 0 ? 2 : 1)) % 3;
    atomic_store(&g_set_display_pacing, next);
    atomic_fetch_add(&g_menu_cfg_ver, 1);
    dm_haptics_android_tap(); settings_save(); dm_overlay_redraw();
}
static void menu_rate_step(int direction) {
    if (!dm_menu_rate_supported()) {
        if (!dm_menu_rs_live() || dm_menu_rs_mode()!=NX_RS_ADAPTIVE) return;
        int rate=dm_rs_target_fps();
        int budget=rate==30 ? (direction<0?60:40) : rate==40 ? (direction<0?30:60) : (direction<0?40:30);
        atomic_store(&g_set_rs_fps,budget);
        atomic_fetch_add(&g_menu_cfg_ver,1);
        LOG("[graphics] adaptive resolution budget %d FPS, guest rate unchanged",budget);
        dm_haptics_android_tap(); settings_save(); dm_overlay_redraw();
        return;
    }
    int previous = atomic_load(&g_set_rate), next;
    if (previous == 30) next = direction < 0 ? -1 : 40;
    else if (previous == 40) next = direction < 0 ? 30 : 60;
    else if (previous == 60) next = direction < 0 ? 40 : -1;
    else if (previous == -1) next = direction < 0 ? 60 : 30;
    else next = direction < 0 ? -1 : 30;
    atomic_store(&g_set_rate, next);
    atomic_fetch_add(&g_menu_cfg_ver, 1);
    LOG("[graphics] live source frame-rate target %d -> %d (-1 unlocked; 40 uses 25 ms)", previous, next);
    dm_haptics_android_tap(); settings_save(); dm_overlay_redraw();
}
static void menu_rs_change(nx_rs_live_config c) {
    unsigned p=nx_rs_live_pack(c);
    if (p && atomic_exchange(&g_set_rs_live,p)!=p) {
        atomic_fetch_add(&g_menu_cfg_ver,1);dm_haptics_android_tap();dm_overlay_redraw();
    }
}
static void menu_rs_mode_step(int direction) {
    nx_rs_live_config c=nx_rs_live_unpack(dm_rs_live_config());
    c.mode=(c.mode+(direction<0?2:1))%3;
    // A fixed 75% target used to carry over as 75..75 and disable adaptation.
    // Open a usable range when entering the mode. Explicit slider edits still win.
    if (c.mode==NX_RS_ADAPTIVE && c.min==c.max) {
        c.min=NX_RS_MIN;
        if (c.max==NX_RS_MIN) c.max=100;
    }
    menu_rs_change(c);
    // Keep the mode and all its controls visible after the row count changes.
    menu_scroll_set(2,ov_settings_max(2));
    settings_save();
}
static void menu_rs_max(int pct) {
    if (!dm_menu_rs_live() || dm_menu_rs_mode()==NX_RS_OFF) return;
    menu_rs_change(nx_rs_live_max(nx_rs_live_unpack(dm_rs_live_config()),nx_rs_snap(pct)));
}
static void menu_drs_toggle(void) {
    if (dm_menu_rs_live()) menu_rs_mode_step(1);
}
static void menu_drs_min(int pct) {
    if (!dm_menu_rs_live() || dm_menu_rs_mode()!=NX_RS_ADAPTIVE) return;
    menu_rs_change(nx_rs_live_min(nx_rs_live_unpack(dm_rs_live_config()),nx_rs_snap(pct)));
}
static void menu_fsr_sharp(int v) {
    if (!dm_rcas_enabled()) return;
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    if (atomic_exchange(&g_set_fsr_sharp, v) != v) { atomic_fetch_add(&g_menu_cfg_ver, 1); dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static void menu_opacity(int v) {   // the slider: a new value is drawn at once and saved when the finger lifts (menu_touch) or with each controller step
    v = v < OV_OPACITY_MIN ? OV_OPACITY_MIN : v > OV_OPACITY_MAX ? OV_OPACITY_MAX : v;
    if (atomic_exchange(&g_set_opacity, v) != v) { dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static void menu_tab(int t) {
    t = (t % OVM_TABS + OVM_TABS) % OVM_TABS;
    int previous = atomic_exchange(&g_diag_flags_page, 0);
    if (atomic_exchange(&g_menu_tab, t) != t || previous) {
        menu_scroll_set(t,0);
        atomic_store(&g_menu_hi,0);
        dm_haptics_android_tap();
    }
    dm_overlay_redraw();
}
static void ed_open(void); static void sp_open(void); static void save_export(void);
static void jni_save_document_picker(const char *method) {
    ANativeActivity *a = g_act;
    if (!a || !a->vm || !a->clazz) return;
    JNIEnv *E = jni_attach(a);
    if (!E) return;
    jclass cls = (*E)->GetObjectClass(E, a->clazz);
    jmethodID choose = cls ? (*E)->GetMethodID(E, cls, method, "()V") : NULL;
    if (choose) (*E)->CallVoidMethod(E, a->clazz, choose);
    if ((*E)->ExceptionCheck(E)) {
        (*E)->ExceptionDescribe(E);
        (*E)->ExceptionClear(E);
        LOG("[RED] [saves] cannot open Android document picker (%s)", method);
    }
    if (cls) (*E)->DeleteLocalRef(E, cls);
    (*a->vm)->DetachCurrentThread(a->vm);
}

static void fg_apply(void) {
    dm_fg_set(atomic_load(&g_set_fg), atomic_load(&g_set_fg_mult), 0, atomic_load(&g_set_fg_flow));
    settings_save();
}
int dm_menu_fg_mult(void) { return atomic_load(&g_set_fg_mult); }
int dm_menu_fg_flow(void) { return atomic_load(&g_set_fg_flow); }
int dm_menu_fg_has_dll(void) {
    const char *dll = getenv("DM_LSFG_DLL");
    return dll && *dll && access(dll, R_OK) == 0;
}
static void jni_fg_dll_picker(void) {
    ANativeActivity *a = g_act;
    if (!a || !a->vm || !a->clazz) return;
    JNIEnv *E = jni_attach(a);
    if (!E) return;
    jclass cls = (*E)->GetObjectClass(E, a->clazz);
    jmethodID choose = cls ? (*E)->GetMethodID(E, cls, "chooseLosslessDll", "()V") : NULL;
    if (choose) (*E)->CallVoidMethod(E, a->clazz, choose);
    if ((*E)->ExceptionCheck(E)) {
        (*E)->ExceptionDescribe(E);
        (*E)->ExceptionClear(E);
        LOG("[RED] [fg] could not open Lossless.dll picker");
    }
    if (cls) (*E)->DeleteLocalRef(E, cls);
    (*a->vm)->DetachCurrentThread(a->vm);
}
static void fg_mult_step(int direction) {
    int n = atomic_load(&g_set_fg_mult);
    atomic_store(&g_set_fg_mult, 2 + ((n - 2 + (direction < 0 ? 2 : 1)) % 3));
    atomic_fetch_add(&g_menu_cfg_ver, 1);
    fg_apply();
}
static void fg_flow_select_mode(int mode) {
    int n=dm_fg_flow_select(mode,atomic_load(&g_set_fg_fixed),atomic_load(&g_set_fg_preset));
    if(atomic_exchange(&g_set_fg_flow,n)==n)return;
    atomic_fetch_add(&g_menu_cfg_ver,1);
    fg_apply();
    menu_scroll_set(3,ov_settings_clamp(3,dm_menu_scroll_units()));
}
static void fg_flow_step(int direction) {
    int mode=dm_fg_flow_mode(dm_menu_fg_flow());
    fg_flow_select_mode((mode+(direction<0?2:1))%3);
}
static void fg_preset_step(int direction) {
    if(dm_fg_flow_mode(dm_menu_fg_flow())!=DM_FG_MODE_ADAPTIVE)return;
    int n=dm_fg_flow_preset_step(dm_menu_fg_flow(),direction);
    atomic_store(&g_set_fg_preset,n);atomic_store(&g_set_fg_flow,n);
    atomic_fetch_add(&g_menu_cfg_ver,1);fg_apply();
}
static void fg_fixed_set(int value) {
    if(dm_fg_flow_mode(dm_menu_fg_flow())!=DM_FG_MODE_FIXED)return;
    int n=dm_fg_flow_select(DM_FG_MODE_FIXED,value,0);
    if(atomic_exchange(&g_set_fg_flow,n)==n)return;
    atomic_store(&g_set_fg_fixed,n);
    atomic_fetch_add(&g_menu_cfg_ver,1);
    dm_fg_set(atomic_load(&g_set_fg),atomic_load(&g_set_fg_mult),0,n);
    dm_overlay_redraw();
}
int vk_pass_dump_user_begin(int delay, int full);
void vk_pass_dump_user_stop(void);
void vk_pass_dump_export_end(void);
static int diag_capture_arm(int delay,int level) {
    if (diag_controls_locked() || !vk_pass_dump_user_begin_level(delay,level)) return 0;
    int full=level==CAPTURE_SNAPSHOTS;
    static const char *const settings[][2] = {
        {"DM_VK_PASSDUMP_FULL", "1"}, {"DM_VK_PASSDUMP_EFFECTS", "0"},
        {"DM_VK_PASSDUMP_DEPTH_STATE", "1"}, {"DM_VK_PASSDUMP_INPUTS", "1"},
        {"DM_VK_PASSDUMP_LIMIT", "96"},
        // Allow the MRT and the later float effects to fit in the same sample.
        {"DM_VK_PASSDUMP_MAX_MB", "80"}, {"DM_VK_PASSDUMP_RAW", "1"},
        {"DM_VK_PASSDUMP_FRAMES", "1"}, {"DM_VK_PASSDUMP_SKIP", "0"},
        {"DM_VK_PASSDUMP_SIZE", "0"},
    };
    static const char *const reports[] = {
        "pass_dump_manifest.tsv", "gpu_draw_inputs.tsv", "surface_usage.tsv",
        "surface_samples.tsv", "surface_samples.raw",
    };
    char path[620];
    for (unsigned i = 0; i < sizeof reports / sizeof reports[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", g_root, reports[i]);
        unlink(path);
    }
    if (full) for (unsigned i = 0; i < sizeof settings / sizeof settings[0]; i++)
        setenv(settings[i][0], settings[i][1], 1);

    extern uint64_t g_tex_frame;
    uint64_t frame = __atomic_load_n(&g_tex_frame, __ATOMIC_RELAXED);
    snprintf(path, sizeof path, "%s/capture_meta.txt", g_root);
    FILE *f = fopen(path, "w");
    if (f) {
        const char *driver = dm_vk_driver_status();
        fprintf(f, "capture=player-armed\npresent_at_arm=%llu\nmode=%s\n"
                   "vulkan_driver=%s\nframe_generation_at_arm=%d\ncapture_delay_presents=%d\n",
                (unsigned long long)frame, full ? "continuous-rolling" : level==CAPTURE_DETAILED?"detailed-metadata":"scaling-metadata",
                driver ? driver : "(unknown)", atomic_load(&g_set_fg), delay);
        fprintf(f,"debug_level=%s\n",capture_level_name(level));
        radv_test_report(f);
        if (full) {
            fputs("snapshot_interval_presents=30\nsnapshot_slots=3\nsurface_tile=16x16\n"
                  "isolated_depth_transfer_control=0.625\n", f);
            for (unsigned i = 0; i < sizeof settings / sizeof settings[0]; i++)
                fprintf(f, "%s=%s\n", settings[i][0], settings[i][1]);
            const char *input_vs = getenv("DM_VK_PASSDUMP_INPUT_VS");
            fprintf(f, "DM_VK_PASSDUMP_INPUT_VS=%016llx\n", input_vs ? strtoull(input_vs, NULL, 16) : 0);
            const char *input_fs = getenv("DM_VK_PASSDUMP_INPUT_FS");
            fprintf(f, "DM_VK_PASSDUMP_INPUT_FS=%016llx\n", input_fs ? strtoull(input_fs, NULL, 16) : 0);
        }
        fclose(f);
    }
    atomic_store(&g_diag_status, DIAG_ARMED);
    LOG("[diagnostics] %s capture started",capture_level_name(level));
    diag_changed();
    return 1;
}
static void diag_export_request(void) {
    int result = vk_pass_dump_export_begin();
    if (result == CAPTURE_EXPORT_WRITE_FAILED) {
        atomic_store(&g_diag_status, DIAG_FAILED);
        diag_changed();
    }
    if (result != CAPTURE_EXPORT_READY) return;
    atomic_store(&g_diag_status, DIAG_EXPORTING);
    ANativeActivity *a = g_act;
    if (!a || !a->vm || !a->clazz) goto failed;
    { void dm_vk_diag_async_drain(void); dm_vk_diag_async_drain(); }
    fflush(stderr); // best-effort snapshot of the current run before SAF selection
    JNIEnv *E = jni_attach(a);
    if (!E) goto failed;
    jclass cls = (*E)->GetObjectClass(E, a->clazz);
    jmethodID call = cls ? (*E)->GetMethodID(E, cls, "exportDiagnostics", "(Ljava/lang/String;)V") : NULL;
    int dispatched = 0;
    if (call) {
        jstring path = (*E)->NewStringUTF(E, g_root);
        if (path) {
            (*E)->CallVoidMethod(E, a->clazz, call, path);
            (*E)->DeleteLocalRef(E, path);
            dispatched = 1;
        }
    }
    if ((*E)->ExceptionCheck(E) || !dispatched) {
        (*E)->ExceptionClear(E);
        LOG("[RED] [diagnostics] standalone Activity lacks the exportDiagnostics bridge");
        dispatched = 0;
    }
    if (cls) (*E)->DeleteLocalRef(E, cls);
    (*a->vm)->DetachCurrentThread(a->vm);
    if (!dispatched) goto failed;
    diag_changed();
    return;
failed:
    atomic_store(&g_diag_status, DIAG_FAILED);
    vk_pass_dump_export_end();
    diag_changed();
}
__attribute__((visibility("default"))) JNIEXPORT void JNICALL
Java_org_nx2a_GameActivity_diagnosticsExported(JNIEnv *E, jclass cls, jint result) {
    (void)E; (void)cls;
    atomic_store(&g_diag_status, result == 1 ? DIAG_EXPORTED :
                 result == 2 ? DIAG_STOPPED : DIAG_FAILED);
    vk_pass_dump_export_end();
    LOG("[diagnostics] report export %s", result == 1 ? "completed" : result == 2 ? "cancelled" : "failed");
    diag_changed();
}
static void menu_do(int item) {
    int prior_page=menu_active_tab();
    if (item == OVM_OVERLAY) { atomic_store(&g_set_overlay, !atomic_load(&g_set_overlay)); atomic_store(&g_overlay, 1); settings_save(); }
    else if (item == OVM_RUMBLE) { int on = !atomic_load(&g_set_rumble); atomic_store(&g_set_rumble, on); dm_haptics_android_set(on); settings_save(); }
    else if (item == OVM_FPS) { atomic_store(&g_set_fps, !atomic_load(&g_set_fps)); settings_save(); }
    else if (item == OVM_FSR) {
        atomic_store(&g_set_upscaler, spatial_mode_next(dm_spatial_mode()));
        atomic_fetch_add(&g_menu_cfg_ver, 1);
        settings_save();
    }
    else if (item == OVM_RCAS) {
        atomic_store(&g_set_rcas, !dm_rcas_enabled());
        atomic_fetch_add(&g_menu_cfg_ver, 1);
        settings_save();
    }
    else if (item == OVM_OUTPUT_HEIGHT) {
        atomic_store(&g_diag_flags_page, 3); atomic_store(&g_menu_hi, -1);
    }
    else if (item == OVM_OUTPUT_BACK || ov_output_preset(item) >= 0) {
        int preset=ov_output_preset(item);
        if (preset>=0) {
            atomic_store(&g_set_output_height,preset);
            atomic_fetch_add(&g_menu_cfg_ver,1);settings_save();
        }
        atomic_store(&g_diag_flags_page,0);atomic_store(&g_menu_hi,5);
    }
    else if (item == OVM_OUTPUT_CUSTOM) menu_output_step(1,1);
    else if (item == OVM_VIVID) { atomic_store(&g_set_vivid, !atomic_load(&g_set_vivid)); atomic_fetch_add(&g_menu_cfg_ver, 1); settings_save(); }
    else if (item == OVM_FSR_SHARP || item == OVM_DRS_MIN || item == OVM_RS_MAX) return;
    else if (item == OVM_RATE) { menu_rate_step(1); return; }
    else if (item == OVM_DISPLAY_PACING) { menu_display_pacing_step(1); return; }
    else if (item == OVM_DRS) { menu_drs_toggle(); return; }
    else if (item == OVM_DRS_NOW || item == OVM_DRS_HOOK) return;
    else if (item == OVM_MODE) { dm_set_opmode(dm_opmode() ? 0 : 1); settings_save(); }   // the game takes it when it goes on
    else if (item == OVM_FG) {
        if (!atomic_load(&g_set_fg) && !dm_menu_fg_has_dll()) {
            jni_fg_dll_picker(); // the system SAF picker, never broad storage permissions
            return;
        }
        atomic_store(&g_set_fg, !atomic_load(&g_set_fg)); fg_apply();
    }
    else if (item == OVM_FG_MULT) fg_mult_step(1);
    else if (item == OVM_FG_FLOW) fg_flow_step(1);
    else if (item==OVM_FG_PRESET) fg_preset_step(1);
    else if (item==OVM_FG_FIXED) return;
    else if (item == OVM_DRIVER) { jni_save_document_picker("chooseVulkanDriver"); return; } // persisted for next process only
    else if (item == OVM_DIAG_OPEN) { atomic_store(&g_diag_flags_page, 1); atomic_store(&g_menu_hi, -1); }
    else if (item == OVM_DIAG_BACK) { atomic_store(&g_diag_flags_page, 0); atomic_store(&g_menu_hi, -1); }
    else if (item == OVM_DIAG_SNAPSHOT || item == OVM_DIAG_DELAY) { diag_option_step(item==OVM_DIAG_DELAY,1); }
    else if (item == OVM_DIAG_CAPTURE) {
        int level=atomic_load(&g_diag_level);
        // Delay applies to snapshot readbacks; metadata starts immediately.
        if (diag_capture_arm(level==CAPTURE_SNAPSHOTS?atomic_load(&g_diag_delay):0,level)) { dm_haptics_android_tap(); menu_close(); }
        return;
    } else if (item == OVM_DIAG_FLAGS || item == OVM_FLAGS_BACK) {
        atomic_store(&g_diag_flags_page, item == OVM_DIAG_FLAGS ? 2 : 1);
        atomic_store(&g_menu_hi, -1);
    } else if (item == OVM_BC_PAGE_OPEN || item == OVM_BC_PAGE_BACK) {
        atomic_store(&g_diag_flags_page, item == OVM_BC_PAGE_OPEN ? 4 : 2);
        atomic_store(&g_menu_hi, -1);
    } else if (ov_radv_flag_index(item) >= 0) {
        if (!radv_test_driver(dm_vk_driver_status())) return;
        unsigned next = atomic_load(&g_radv_pending) ^ (1u << ov_radv_flag_index(item));
        if (radv_test_save(g_root, next)) atomic_store(&g_radv_pending, next);
        else LOG("[RED] [diagnostics] could not save RADV test flags");
        diag_changed();
    }
    else if (item == OVM_DIAG_EXPORT) { diag_export_request(); return; }
    else if (item == OVM_DIAG_STOP) {
        if (vk_pass_dump_user_active()) {
            vk_pass_dump_user_stop();
            atomic_store(&g_diag_status, DIAG_STOPPED);
            diag_changed();
        }
        return;
    }
    else if (item == OVM_DIAG_STATUS) return;
    else if (item == OVM_TAB) { menu_tab(atomic_load(&g_menu_tab) + 1); return; }
    else if (item == OVM_EDIT) { dm_haptics_android_tap(); ed_open(); return; }
    else if (item == OVM_OPACITY) return;   // (the slider is dragged, or stepped with left and right)
    else if (item == OVM_EXPORT) { if (atomic_load(&g_sv_st) == OVX_BUSY) return; jni_save_document_picker("chooseSaveExport"); }
    else if (item == OVM_IMPORT) { jni_save_document_picker("chooseSaveImport"); return; }
    if (prior_page!=menu_active_tab()) menu_scroll_set(menu_active_tab(),0);
    if (item >= 0 && item < OVM_N) dm_haptics_android_tap();
    if (item == OVM_RESUME) menu_close(); else dm_overlay_redraw();
}
static void menu_slider_set(int item,float x,const float p[4]) {
    float f=ov_settings_fraction(x,p);
    if(item==OVM_OPACITY) menu_opacity(OV_OPACITY_MIN+5*(int)lroundf(f*(OV_OPACITY_MAX-OV_OPACITY_MIN)/5));
    else if(item==OVM_FSR_SHARP) menu_fsr_sharp(5*(int)lroundf(f*20));
    else if(item==OVM_DRS_MIN) menu_drs_min(nx_rs_slider_value(f));
    else if(item==OVM_RS_MAX) menu_rs_max(nx_rs_slider_value(f));
    else if(item==OVM_FG_FIXED)fg_fixed_set(25+5*(int)lroundf(f*15));
}
static void menu_touch(const dm_java_event *e,float W,float H) {
    int act=e->action&AMOTION_EVENT_ACTION_MASK, ai=e->action>>AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i=act==AMOTION_EVENT_ACTION_DOWN||act==AMOTION_EVENT_ACTION_UP?0:ai;
    int id=i<e->pointers?e->ptr[i].id&31:0;
    float x=i<e->pointers?e->ptr[i].x:0,y=i<e->pointers?e->ptr[i].y:0,p[4],v[4];
    ov_menu_rect(W,H,p);ov_settings_view(p,v);
    int page=menu_active_tab(),scroll=ov_settings_clamp(page,dm_menu_scroll_units());
    int c=ctl_at(x,y,W,H),row=ov_settings_hit(p,page,scroll,x,y);
    // The floating menu control is hidden while paused; it must not steal panel touches.
    if(row==-2&&c>=0&&OV_CTLS[c].kind==OV_MENU)row=-3;
    int item=row>=0?ov_menu_item(page,row):-1;
    if(g_menu_ptr>=0&&(W!=g_menu_down_w||H!=g_menu_down_h)){
        if(g_menu_gesture==OV_SETTINGS_SLIDER)settings_save();
        g_menu_ptr=-1;atomic_store(&g_menu_hi,-1);dm_overlay_redraw();
        return;
    }
    if(act==AMOTION_EVENT_ACTION_DOWN||act==AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if(g_menu_ptr>=0)return;
        g_menu_ptr=id;g_menu_row=row;g_menu_down_x=x;g_menu_down_y=y;
        g_menu_down_scroll=scroll;g_menu_down_page=page;g_menu_gesture=OV_SETTINGS_PENDING;
        g_menu_down_w=W;g_menu_down_h=H;
        if(item==OVM_TAB){int t=(int)((x-v[0])*OVM_TABS/v[2]);menu_tab(t<0?0:t>=OVM_TABS?OVM_TABS-1:t);}
        atomic_store(&g_menu_hi,item>=0?row:-1);dm_overlay_redraw();
    } else if(act==AMOTION_EVENT_ACTION_MOVE&&g_menu_ptr>=0&&page==g_menu_down_page) {
        for(int k=0;k<e->pointers;k++)if((e->ptr[k].id&31)==g_menu_ptr){
            float kx=e->ptr[k].x,ky=e->ptr[k].y,dy=ky-g_menu_down_y,dx=kx-g_menu_down_x;
            int down=g_menu_row,down_item=down>=0?ov_menu_item(page,down):-1;
            int in_body=g_menu_down_y>=v[1]&&g_menu_down_y<v[1]+v[3]&&g_menu_down_x>=v[0]&&g_menu_down_x<v[0]+v[2];
            int slider=ov_settings_slider(down_item) && (down_item != OVM_FSR_SHARP || dm_rcas_enabled()) && g_menu_down_x>=v[0]+v[2]*OV_SETTINGS_SLIDER_HIT;
            if(in_body)g_menu_gesture=ov_settings_gesture(slider,g_menu_gesture,dx,dy,v[3]/OV_SETTINGS_VIEW_ROWS);
            if(g_menu_gesture==OV_SETTINGS_SCROLL){
                if(atomic_exchange(&g_menu_hi,-1)!=-1)dm_overlay_redraw();
                menu_scroll_set(page,g_menu_down_scroll-(int)lroundf(dy*OV_SETTINGS_UNIT*OV_SETTINGS_VIEW_ROWS/v[3]));
            }else if(g_menu_gesture==OV_SETTINGS_SLIDER)menu_slider_set(down_item,kx,p);
            else {
                int hit=ov_settings_hit(p,page,scroll,kx,ky),hi=hit==down&&down_item>=0?down:-1;
                if(atomic_exchange(&g_menu_hi,hi)!=hi)dm_overlay_redraw();
            }
        }
    } else if((act==AMOTION_EVENT_ACTION_UP||act==AMOTION_EVENT_ACTION_POINTER_UP)&&id==g_menu_ptr){
        int down=g_menu_row,gesture=g_menu_gesture;g_menu_ptr=-1;atomic_store(&g_menu_hi,-1);
        if(page==g_menu_down_page){
            if(gesture==OV_SETTINGS_SLIDER){menu_slider_set(ov_menu_item(page,down),x,p);settings_save();}
            else if(gesture==OV_SETTINGS_PENDING&&row==down){
                // Large horizontal motions are not taps; vertical drags may end on the same row.
                if(fmaxf(fabsf(x-g_menu_down_x),fabsf(y-g_menu_down_y))<v[3]/OV_SETTINGS_VIEW_ROWS*0.14f){
                    if (ov_settings_slider(item)) {
                        if ((item != OVM_FSR_SHARP || dm_rcas_enabled()) && x >= v[0] + v[2]*OV_SETTINGS_SLIDER_HIT) {
                            menu_slider_set(item, x, p);
                            settings_save();
                        }
                    }
                    else if(item==OVM_FG_FLOW){int mode=ov_settings_flow_hit(p,x);if(mode>=0){fg_flow_select_mode(mode);dm_haptics_android_tap();}else menu_do(item);}
                    else if(item==OVM_OUTPUT_CUSTOM){menu_output_step(x<p[0]+p[2]*0.5f?-1:1,1);dm_haptics_android_tap();}
                    else if(item>=0&&item!=OVM_TAB)menu_do(item);
                    else if(row==-2||row==-3){dm_haptics_android_tap();menu_close();}
                }
            }
        }
        dm_overlay_redraw();
    } else if(act==AMOTION_EVENT_ACTION_CANCEL){
        if(g_menu_gesture==OV_SETTINGS_SLIDER)settings_save();
        g_menu_ptr=-1;atomic_store(&g_menu_hi,-1);dm_overlay_redraw();
    }
}
static void ed_key(uint64_t bit); static void sp_key(uint64_t bit);
static void menu_key(uint64_t bit) {   // a controller key pressed while the menu is open: up and down go through the rows, left and right change the tab or the
    if (atomic_load(&g_edit)) { ed_key(bit); return; }   // opacity on their rows, L and R change the tab anywhere, A does the row, B and + close
    if (atomic_load(&g_sp_on)) { sp_key(bit); return; }
    int hi = atomic_load(&g_menu_hi), tab = menu_active_tab(), item = hi >= 0 ? ov_menu_item(tab, hi) : -1;
    if (bit == DM_BTN_UP || bit == DM_BTN_DOWN) {
        for (int k = 0; k < OVM_ROWS; k++) { hi = hi < 0 ? (bit == DM_BTN_UP ? OVM_ROWS - 1 : 1) : (hi + (bit == DM_BTN_UP ? OVM_ROWS - 1 : 1)) % OVM_ROWS; if (ov_menu_item(tab, hi) >= 0) break; }
        menu_scroll_set(tab,ov_settings_reveal(tab,dm_menu_scroll_units(),hi));
        atomic_store(&g_menu_hi, hi); dm_overlay_redraw();
    } else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_OPACITY) { menu_opacity(atomic_load(&g_set_opacity) + (bit == DM_BTN_LEFT ? -5 : 5)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) &&
             (item == OVM_OUTPUT_HEIGHT || item == OVM_OUTPUT_CUSTOM))
        menu_output_step(bit == DM_BTN_LEFT ? -1 : 1, item == OVM_OUTPUT_CUSTOM);
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_FSR_SHARP && dm_rcas_enabled()) { menu_fsr_sharp(atomic_load(&g_set_fsr_sharp) + (bit == DM_BTN_LEFT ? -5 : 5)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_DRS_MIN) { menu_drs_min(dm_menu_drs_min() + (bit == DM_BTN_LEFT ? -NX_RS_STEP : NX_RS_STEP)); settings_save(); }
    else if ((bit==DM_BTN_LEFT || bit==DM_BTN_RIGHT) && item==OVM_RS_MAX) {menu_rs_max(dm_menu_rs_max()+(bit==DM_BTN_LEFT?-NX_RS_STEP:NX_RS_STEP));settings_save();}
    else if ((bit==DM_BTN_LEFT || bit==DM_BTN_RIGHT) && item==OVM_DRS && dm_menu_rs_live()) menu_rs_mode_step(bit==DM_BTN_LEFT?-1:1);
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_RATE) { menu_rate_step(bit == DM_BTN_LEFT ? -1 : 1); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_DISPLAY_PACING)
        menu_display_pacing_step(bit == DM_BTN_LEFT ? -1 : 1);
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_FG_MULT) { fg_mult_step(bit == DM_BTN_LEFT ? -1 : 1); dm_overlay_redraw(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && (item==OVM_DIAG_SNAPSHOT || item==OVM_DIAG_DELAY)) { diag_option_step(item==OVM_DIAG_DELAY,bit==DM_BTN_LEFT?-1:1); }
    else if ((bit==DM_BTN_LEFT || bit==DM_BTN_RIGHT) && item==OVM_FG_FIXED){fg_fixed_set(dm_menu_fg_flow()+(bit==DM_BTN_LEFT?-5:5));settings_save();dm_overlay_redraw();}
    else if ((bit==DM_BTN_LEFT || bit==DM_BTN_RIGHT) && item==OVM_FG_PRESET){fg_preset_step(bit==DM_BTN_LEFT?-1:1);dm_overlay_redraw();}
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_FG_FLOW) { fg_flow_step(bit == DM_BTN_LEFT ? -1 : 1); dm_overlay_redraw(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_TAB) menu_tab(atomic_load(&g_menu_tab) + (bit == DM_BTN_LEFT ? -1 : 1));
    else if (bit == DM_BTN_L || bit == DM_BTN_ZL || bit == DM_BTN_R || bit == DM_BTN_ZR) {
        menu_tab(atomic_load(&g_menu_tab) + (bit == DM_BTN_L || bit == DM_BTN_ZL ? -1 : 1));
        /* menu_tab owns the new page selection and scroll position. */
    }
    else if (bit == DM_BTN_A) menu_do(hi < 0 ? OVM_RESUME : item);
    else if (bit == DM_BTN_B && tab == OVM_OUTPUT_PAGE) menu_do(OVM_OUTPUT_BACK);
    else if (bit == DM_BTN_B || bit == DM_BTN_PLUS) menu_close();
}

// ---- the save manager (saves_android.c): Export save copies the game's committed save to the files folder's saves/ on a thread of its own (the row shows it
// copying, then the export's name); Import save opens the picker, in the menu's panel (overlay_layout.h OVS_*): the saves there newest first, a page of
// OVM_ROWS - 2 (left and right, L and R page), Back. A save chosen asks first; the import then waits for the next start (the save is not touched while the
// game runs) and the app ends, as the panel says. A controller: up and down choose, A does, B goes back; a finger taps a row, or outside the panel to go back ----
#define SP_MAX 64
#define SP_PER (OVM_ROWS - 2)
static pthread_mutex_t g_sp_mu = PTHREAD_MUTEX_INITIALIZER;   // the picker's list and the export's note
static struct { int n, page, confirm, closing, ptr, row; dm_save_entry e[SP_MAX], pick; } g_sp = {.ptr = -1};
static char g_sv_note[96];
int dm_save_note(char *out, int cap) { pthread_mutex_lock(&g_sp_mu); snprintf(out, (size_t)cap, "%s", g_sv_note); pthread_mutex_unlock(&g_sp_mu); return atomic_load(&g_sv_st); }
static void *export_run(void *a) {
    (void)a; char name[64], err[600]; int r = dm_saves_export("", name, sizeof name, err, sizeof err);
    pthread_mutex_lock(&g_sp_mu); snprintf(g_sv_note, sizeof g_sv_note, "%s", r ? err : name); pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sv_st, !r ? OVX_DONE : r == -ENOENT ? OVX_NOSAVE : OVX_FAILED); atomic_fetch_add(&g_sv_n, 1); dm_overlay_redraw();
    return NULL;
}
static void save_export(void) {
    pthread_t t; atomic_store(&g_sv_st, OVX_BUSY); dm_overlay_redraw();
    if (pthread_create(&t, NULL, export_run, NULL)) { atomic_store(&g_sv_st, OVX_FAILED); LOG("[RED] [saves] cannot start the export"); } else pthread_detach(t);
}
static void sp_changed(void) { atomic_fetch_add(&g_sp_ver, 1); dm_overlay_redraw(); }
static int sp_on_page(void) { int k = g_sp.n - g_sp.page * SP_PER; return k < 0 ? 0 : k > SP_PER ? SP_PER : k; }   // the caller holds g_sp_mu
static int sp_selectable(int row) {   // the rows a controller and a finger can choose
    pthread_mutex_lock(&g_sp_mu);
    int ok = g_sp.closing ? 0 : g_sp.confirm ? row == OVM_ROWS - 2 || row == OVM_ROWS - 1 : (row >= 1 && row <= sp_on_page()) || row == OVM_ROWS - 1;
    pthread_mutex_unlock(&g_sp_mu); return ok;
}
static void sp_open(void) {
    pthread_mutex_lock(&g_sp_mu);
    int n = g_sp.n = dm_saves_list(g_sp.e, SP_MAX); g_sp.page = g_sp.confirm = g_sp.closing = 0; g_sp.ptr = -1;
    pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sp_hi, n ? 1 : OVM_ROWS - 1); atomic_store(&g_sp_on, 1); sp_changed();
    dm_app_notice(DM_NOTICE_PANEL);   // the app: its drawer steps aside (the picker is drawn under it otherwise)
    LOG("[saves] picker opened: %d saves in %s", n, dm_saves_dir());
}
static void sp_back(void) {   // the confirmation → the list → the menu (nothing once the import is under way)
    pthread_mutex_lock(&g_sp_mu); int closing = g_sp.closing, confirm = g_sp.confirm; if (!closing) g_sp.confirm = 0; g_sp.ptr = -1; pthread_mutex_unlock(&g_sp_mu);
    if (closing) return;
    dm_haptics_android_tap();
    if (confirm) { atomic_store(&g_sp_hi, 1); sp_changed(); return; }
    atomic_store(&g_sp_on, 0); atomic_store(&g_menu_hi, -1); dm_overlay_redraw();
}
static void *sp_end(void *a) {   // the panel's note shows for a moment, then the app ends; the next start imports the save (saves_android.c dm_saves_start)
    (void)a; sleep(3); LOG("[saves] the app ends for the import"); _exit(0);
}
static void sp_do(int row) {
    if (!sp_selectable(row)) return;
    dm_haptics_android_tap();
    if (row == OVM_ROWS - 1) { sp_back(); return; }
    pthread_mutex_lock(&g_sp_mu);
    if (!g_sp.confirm) { g_sp.pick = g_sp.e[g_sp.page * SP_PER + row - 1]; g_sp.confirm = 1; pthread_mutex_unlock(&g_sp_mu); atomic_store(&g_sp_hi, OVM_ROWS - 2); sp_changed(); return; }
    char name[64]; snprintf(name, sizeof name, "%s", g_sp.pick.name);
    pthread_mutex_unlock(&g_sp_mu);
    if (dm_saves_request_import(name)) return;
    pthread_mutex_lock(&g_sp_mu); g_sp.closing = 1; pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sp_hi, -1); sp_changed();
    pthread_t t; if (pthread_create(&t, NULL, sp_end, NULL)) sp_end(NULL); else pthread_detach(t);
}
static void sp_page(int d) {
    pthread_mutex_lock(&g_sp_mu); int pages = (g_sp.n + SP_PER - 1) / SP_PER, p = g_sp.page + d, ok = !g_sp.confirm && !g_sp.closing && p >= 0 && p < pages;
    if (ok) g_sp.page = p;
    int k = sp_on_page(); pthread_mutex_unlock(&g_sp_mu);
    if (!ok) return;
    int hi = atomic_load(&g_sp_hi); if (hi >= 1 && hi < OVM_ROWS - 1 && hi > k) atomic_store(&g_sp_hi, k);
    dm_haptics_android_tap(); sp_changed();
}
static void sp_key(uint64_t bit) {
    int hi = atomic_load(&g_sp_hi);
    if (bit == DM_BTN_UP || bit == DM_BTN_DOWN) {
        for (int k = 0; k < OVM_ROWS; k++) { hi = hi < 0 ? (bit == DM_BTN_UP ? OVM_ROWS - 1 : 0) : (hi + (bit == DM_BTN_UP ? OVM_ROWS - 1 : 1)) % OVM_ROWS; if (sp_selectable(hi)) break; }
        if (sp_selectable(hi)) { atomic_store(&g_sp_hi, hi); sp_changed(); }
    } else if (bit == DM_BTN_LEFT || bit == DM_BTN_L || bit == DM_BTN_ZL) sp_page(-1);
    else if (bit == DM_BTN_RIGHT || bit == DM_BTN_R || bit == DM_BTN_ZR) sp_page(1);
    else if (bit == DM_BTN_A) sp_do(hi);
    else if (bit == DM_BTN_B) sp_back();
}
static void sp_touch(const dm_java_event *e, float W, float H) {   // a row is done when the finger that went down on it lifts there; outside the panel goes back
    int act = e->action & AMOTION_EVENT_ACTION_MASK, ai = e->action >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = i < e->pointers ? e->ptr[i].id & 31 : 0;
    int row = i < e->pointers ? ov_menu_row_at(e->ptr[i].x, e->ptr[i].y, W, H) : -1;
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_sp.ptr >= 0) return;
        g_sp.ptr = id; g_sp.row = row;
        if (sp_selectable(row)) { atomic_store(&g_sp_hi, row); sp_changed(); }
    } else if ((act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) && id == g_sp.ptr) {
        int down = g_sp.row; g_sp.ptr = -1;
        if (row == down && row == -2) sp_back(); else if (row == down) sp_do(row);
    } else if (act == AMOTION_EVENT_ACTION_CANCEL) g_sp.ptr = -1;
}
static void sp_size(char *out, int cap, const dm_save_entry *s) {
    if (s->bytes >= 1 << 20) snprintf(out, (size_t)cap, "%ld file%s, %.1f MB", s->files, s->files == 1 ? "" : "s", s->bytes / 1048576.0);
    else snprintf(out, (size_t)cap, "%ld file%s, %lld KB", s->files, s->files == 1 ? "" : "s", (s->bytes + 1023) / 1024);
}
#define SP_ROW(i, st, ...) do { rows[i].style = st; snprintf(rows[i].left, sizeof rows[i].left, __VA_ARGS__); } while (0)
int dm_save_rows(ov_srow rows[OVM_ROWS]) {   // (gfx_vk_present.c ov_save_panel)
    if (!atomic_load(&g_sp_on)) return 0;
    memset(rows, 0, sizeof(ov_srow) * OVM_ROWS);
    pthread_mutex_lock(&g_sp_mu);
    if (g_sp.closing) {
        SP_ROW(0, OVS_TITLE, "Importing the save"); SP_ROW(1, OVS_ITEM, "%s", g_sp.pick.name); sp_size(rows[1].right, sizeof rows[1].right, &g_sp.pick);
        SP_ROW(2, OVS_NOTE, "The game closes now. Open it again:"); SP_ROW(3, OVS_NOTE, "the save is imported as it starts.");
    } else if (g_sp.confirm) {
        SP_ROW(0, OVS_TITLE, "Import this save?"); SP_ROW(1, OVS_ITEM, "%s", g_sp.pick.name); sp_size(rows[1].right, sizeof rows[1].right, &g_sp.pick);
        SP_ROW(2, OVS_NOTE, "Your current save is exported first,"); SP_ROW(3, OVS_NOTE, "then the game closes: open it again.");
        SP_ROW(OVM_ROWS - 2, OVS_BUTTON, "Import and close"); SP_ROW(OVM_ROWS - 1, OVS_BACK, "Cancel");
    } else {
        int pages = (g_sp.n + SP_PER - 1) / SP_PER, k = sp_on_page();
        SP_ROW(0, OVS_TITLE, "Import a save"); if (pages > 1) snprintf(rows[0].right, sizeof rows[0].right, "page %d of %d", g_sp.page + 1, pages);
        for (int j = 0; j < k; j++) { const dm_save_entry *s = &g_sp.e[g_sp.page * SP_PER + j]; SP_ROW(1 + j, OVS_ITEM, "%s", s->name); sp_size(rows[1 + j].right, sizeof rows[1 + j].right, s); }
        if (!g_sp.n) {
            const char *d = strstr(dm_saves_dir(), "Android/data/");
            SP_ROW(1, OVS_NOTE, "No saves yet. Export one, or put a save folder"); SP_ROW(2, OVS_NOTE, "(a console's, as its save tools copy it) in");
            SP_ROW(3, OVS_NOTE, "%s", d ? d : dm_saves_dir());
        }
        SP_ROW(OVM_ROWS - 1, OVS_BACK, "Back");
    }
    pthread_mutex_unlock(&g_sp_mu);
    return 1;
}

// ---- the player's drawer (jni_android.c): the host menu's own rows, driven from the app. The menu's state
// lives in the g_set_* atomics and the save manager; the drawer reads and sets them through these, and the
// menu itself never opens from input in the player (menu_open's g_play gate). Every set saves settings.txt and
// redraws the presented frame, as the menu's own rows do.
int dm_menu_get(int what) {
    switch (what) {
    case 0: return atomic_load(&g_set_overlay);
    case 1: return atomic_load(&g_set_opacity);
    case 2: return atomic_load(&g_set_rumble);
    case 3: return atomic_load(&g_set_fps);
    case 4: return dm_opmode() != 0;
    }
    return 0;
}
void dm_menu_overlay_set(int on) { atomic_store(&g_set_overlay, on != 0); atomic_store(&g_overlay, 1); settings_save(); dm_overlay_redraw(); }
int dm_menu_overlay_get(void) { return atomic_load(&g_set_overlay); }
void dm_menu_opacity_set(int v) { menu_opacity(v < OV_OPACITY_MIN ? OV_OPACITY_MIN : v > OV_OPACITY_MAX ? OV_OPACITY_MAX : v); settings_save(); }
int dm_menu_opacity_get(void) { return atomic_load(&g_set_opacity); }
void dm_menu_rumble_set(int on) { atomic_store(&g_set_rumble, on != 0); dm_haptics_android_set(on); settings_save(); }
int dm_menu_rumble_get(void) { return atomic_load(&g_set_rumble); }
void dm_menu_fps_set(int on) { atomic_store(&g_set_fps, on != 0); settings_save(); }
int dm_menu_fps_get(void) { return atomic_load(&g_set_fps); }
void dm_menu_mode_set(int docked) { dm_set_opmode(docked ? 1 : 0); settings_save(); }
int dm_menu_mode_get(void) { return dm_opmode() != 0; }
void dm_menu_edit_open(void) { if (atomic_load(&g_running) && !atomic_load(&g_menu)) menu_open(-1); if (atomic_load(&g_menu)) ed_open(); }   // the editor lives inside the menu's hold
void dm_menu_export(void) { save_export(); }
char *dm_menu_saves(void);   // implemented here: the export folder's saves as a JSON array (the drawer's list); free() it
char *dm_menu_saves(void) {
    dm_save_entry e[64]; int n = dm_saves_list(e, 64);
    size_t cap = 64 + (size_t)(n > 0 ? n : 0) * 96; char *out = malloc(cap); if (!out) return NULL;
    size_t o = (size_t)snprintf(out, cap, "[");
    for (int i = 0; i < n; i++) o += (size_t)snprintf(out + o, cap - o, "%s\"%s\"", i ? "," : "", e[i].name);
    snprintf(out + o, cap - o, "]");
    return out;
}
int dm_menu_import(const char *name) { return name && *name ? dm_saves_request_import(name) : 0; }   // 1: the import is set (the app ends; it happens at the next start)
int dm_menu_export_note(char *out, int cap) { return dm_save_note(out, cap); }   // the export's outcome line (OVX_*, dm_save_note)

// ---- the player's pad (android-virtual-pad): the app draws the overlay, the host keeps the hit test. The
// two exports hand the app the same data the hit test reads: the active layout's controls (per game, with the
// player's own offsets, in window fractions) and the live state (which controls pointers hold, the sticks'
// knob offsets, the pad bits, how many controllers are attached, and the host's own UI up — the pause menu or
// the layout editor, whose drawing the app's pad steps aside for: the app draws over the game's frame). The
// version ticks on every edit, the w/h say which window the fractions were computed at.
static const char *pad_kind_name(int kind) { return kind == OV_STICK_L || kind == OV_STICK_R ? "stick" : kind == OV_DPAD ? "dpad" : kind == OV_MENU ? "menu" : "button"; }
char *dm_pad_layout_json(void) {
    ANativeWindow *w = dm_front_window(); float W = w ? (float)ANativeWindow_getWidth(w) : 1, H = w ? (float)ANativeWindow_getHeight(w) : 1;
    int L = dm_overlay_layout();
    size_t cap = 512 + (size_t)DM_AOV_N * 160; char *out = malloc(cap); if (!out) return NULL;
    size_t o = (size_t)snprintf(out, cap, "{\"layout\":\"%s\",\"ver\":%d,\"opacity\":%d,\"w\":%.0f,\"h\":%.0f,\"controls\":[",
                                LAYOUT_NAMES[L], atomic_load(&g_cust_ver), atomic_load(&g_set_opacity), (double)W, (double)H);
    for (int i = 0; i < DM_AOV_N; i++) {
        const ov_ctl *c = &OV_CTLS[i]; float b[4]; ov_box(c, W, H, b);   // b: centre x, y and HALF width, height, in window px — the app draws the same boxes the hit test uses
        float cx = b[0] / W, cy = b[1] / H, hw = b[2] / W, hh = b[3] / H;
        o += (size_t)snprintf(out + o, cap - o, "%s{\"n\":\"%s\",\"k\":\"%s\",\"b\":%llu,\"x\":%.5f,\"y\":%.5f,\"hw\":%.5f,\"hh\":%.5f}",
                              i ? "," : "", c->name, pad_kind_name(c->kind), (unsigned long long)c->btn, (double)cx, (double)cy, (double)hw, (double)hh);
    }
    snprintf(out + o, cap - o, "]}");
    return out;
}
char *dm_pad_state_json(void) {
    int held[DM_AOV_N] = {0};
    for (int p = 0; p < 32; p++) { int c = g_ptr_ctl[p] - 1; if (c >= 0 && c < DM_AOV_N) held[c] = 1; }
    size_t cap = 256 + (size_t)DM_AOV_N * 8; char *out = malloc(cap); if (!out) return NULL;
    size_t o = (size_t)snprintf(out, cap, "{\"v\":%d,\"e\":%d,\"m\":%d,\"pads\":%d,\"btn\":%llu,\"p\":[", atomic_load(&g_cust_ver),
                                atomic_load(&g_edit) ? 1 : 0, atomic_load(&g_menu) ? 1 : 0,
                                atomic_load(&g_pads), (unsigned long long)(g_btn | g_touch_btn));
    int first = 1;
    for (int i = 0; i < DM_AOV_N; i++) if (held[i]) { o += (size_t)snprintf(out + o, cap - o, "%s%d", first ? "" : ",", i); first = 0; }
    o += (size_t)snprintf(out + o, cap - o, "],\"k\":[[%.4f,%.4f],[%.4f,%.4f]]}",
                          atomic_load(&g_knob[0][0]) / 10000.0, atomic_load(&g_knob[0][1]) / 10000.0,
                          atomic_load(&g_knob[1][0]) / 10000.0, atomic_load(&g_knob[1][1]) / 10000.0);
    return out;
}

// ---- the layout editor (overlay_layout.h OVE_*): opened from the menu, the game stays held. A finger on a control chooses it and drags it; a second finger
// pinches it bigger or smaller; - and + resize the chosen control, or every control when none is chosen; Reset puts the layout's places and sizes back;
// Save keeps the editor's layout (settings.txt, the next start too) and Cancel throws it away, asking first when something changed. Either goes back to the
// menu. A controller: + saves, B cancels; in the prompt A throws away and B goes back to editing. It edits the layout in use (tablet or phone) ----
static struct { int ptr, ptr2, sel, held, prompt, dirty, bdown, bar; float gx, gy, d0, s0; } g_ed = {-1, -1, -1, -1};   // bar: ptr went down on the toolbar or prompt
static void ed_publish(void) { atomic_store(&g_ed_st, g_ed.prompt | g_ed.dirty << 1 | (atomic_load(&g_set_grid) ? OVE_GRID_ON : 0) | (g_ed.held + 1) << 4 | (g_ed.sel + 1) << 8); dm_overlay_redraw(); }
static void ed_open(void) {
    for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) for (int k = 0; k < 3; k++) atomic_store(&g_cust[1][l][i][k], atomic_load(&g_cust[0][l][i][k]));
    g_ed.ptr = g_ed.ptr2 = g_ed.sel = g_ed.held = g_ed.bdown = -1; g_ed.prompt = g_ed.dirty = g_ed.bar = 0; g_menu_ptr = -1;
    atomic_store(&g_edit, 1); atomic_fetch_add(&g_cust_ver, 1); ed_publish();
    dm_app_notice(DM_NOTICE_PANEL);   // the app: its drawer steps aside (the editor is drawn under it otherwise)
    LOG("[overlay] layout editor opened (%s layout)", LAYOUT_NAMES[dm_overlay_layout()]);
}
static void ed_close(int save) {
    if (save) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) for (int k = 0; k < 3; k++) atomic_store(&g_cust[0][l][i][k], atomic_load(&g_cust[1][l][i][k]));
    atomic_store(&g_edit, 0); atomic_fetch_add(&g_cust_ver, 1); g_menu_ptr = -1; atomic_store(&g_menu_hi, -1);
    if (save) settings_save();
    dm_haptics_android_tap(); dm_overlay_redraw();
    LOG("[overlay] layout editor closed: %s", save ? "the layout is saved" : g_ed.dirty ? "the changes are thrown away" : "no changes");
}
static void ed_cancel(void) { if (g_ed.dirty && !g_ed.prompt) { g_ed.prompt = 1; g_ed.held = -1; dm_haptics_android_tap(); ed_publish(); } else if (!g_ed.prompt) ed_close(0); }
static float ed_size(int l, int i) { int z = atomic_load(&g_cust[1][l][i][2]); return z ? z / 1000.0f : 1; }
static void ed_resize(int l, int i, float s) { s = fminf(fmaxf(s, OVE_SCALE_MIN), OVE_SCALE_MAX); atomic_store(&g_cust[1][l][i][2], (int)lroundf(s * 1000)); g_ed.dirty = 1; }
static void ed_do(int b) {
    int l = dm_overlay_layout();
    if (b == OVE_SMALLER || b == OVE_BIGGER) { float f = b == OVE_BIGGER ? 1.1f : 1 / 1.1f; for (int i = 0; i < OV_N; i++) if (g_ed.sel < 0 || i == g_ed.sel) ed_resize(l, i, ed_size(l, i) * f);
        atomic_fetch_add(&g_cust_ver, 1); }
    else if (b == OVE_RESET) { for (int i = 0; i < OV_N; i++) for (int k = 0; k < 3; k++) atomic_store(&g_cust[1][l][i][k], 0); g_ed.sel = -1; g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1); }
    else if (b == OVE_GRID) { atomic_store(&g_set_grid, !atomic_load(&g_set_grid)); settings_save(); }   // a setting, saved now: Cancel does not undo it
    else if (b == OVE_CANCEL) { ed_cancel(); return; }
    else if (b == OVE_SAVE) { ed_close(1); return; }
    else if (b == OVE_DISCARD) { ed_close(0); return; }
    else if (b == OVE_KEEP) g_ed.prompt = 0;
    dm_haptics_android_tap(); ed_publish();
}
static void ed_key(uint64_t bit) {
    if (g_ed.prompt) { if (bit == DM_BTN_A) ed_do(OVE_DISCARD); else if (bit == DM_BTN_B) ed_do(OVE_KEEP); return; }
    if (bit == DM_BTN_PLUS) ed_do(OVE_SAVE); else if (bit == DM_BTN_B) ed_do(OVE_CANCEL);
}
static void ed_drag(float x, float y, float W, float H) {   // the chosen control's centre follows the finger, kept on the screen
    int l = dm_overlay_layout(); float b[4]; ov_box(&OV_LAYOUTS[l][g_ed.sel], W, H, b);
    float step = atomic_load(&g_set_grid) ? H / OVE_GRID_ROWS : 0;
    float px = ov_drag_pos(x + g_ed.gx, b[2], W, step), py = ov_drag_pos(y + g_ed.gy, b[3], H, step);
    cust_place(1, l, g_ed.sel, px / W, py / H); g_ed.dirty = 1;
}
static void ed_touch(const dm_java_event *e, float W, float H) {   // the prompt's buttons, else the toolbar's, else the controls
    int act = e->action & AMOTION_EVENT_ACTION_MASK, ai = e->action >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = i < e->pointers ? e->ptr[i].id & 31 : 0, l = dm_overlay_layout();
    float x = i < e->pointers ? e->ptr[i].x : 0, y = i < e->pointers ? e->ptr[i].y : 0, tb[4], pr[4]; ov_ed_rect(W, H, tb); ov_ed_prompt_rect(W, H, pr);
    int at = g_ed.prompt ? ov_ed_button_at(x, y, pr, OVE_DISCARD, 2) : ov_ed_button_at(x, y, tb, 0, OVE_N);   // a button under the finger
    int on_bar = !g_ed.prompt && x >= tb[0] && x < tb[0] + tb[2] && y >= tb[1] && y < tb[1] + tb[3];
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_ed.prompt || on_bar) {   // a button: done when the finger lifts on it
            if (g_ed.ptr < 0) { g_ed.bdown = at; g_ed.ptr = id; g_ed.held = at; g_ed.bar = 1; ed_publish(); }   // (the chosen control stays chosen for - and +)
            return;
        }
        if (g_ed.ptr >= 0 && !g_ed.bar && g_ed.sel >= 0 && g_ed.ptr2 < 0) {   // a second finger: the pinch, from the two fingers' distance now
            for (int k = 0; k < e->pointers; k++) if ((e->ptr[k].id & 31) == g_ed.ptr)
                g_ed.d0 = hypotf(x - e->ptr[k].x, y - e->ptr[k].y);
            g_ed.ptr2 = id; g_ed.s0 = ed_size(l, g_ed.sel); return;
        }
        if (g_ed.ptr >= 0) return;
        int c = ctl_at(x, y, W, H); g_ed.sel = c; g_ed.ptr = c >= 0 ? id : -1; g_ed.bdown = -1; g_ed.bar = 0;   // a control is chosen (nothing: none is)
        if (c >= 0) { float b[4]; ov_box(&OV_LAYOUTS[l][c], W, H, b); g_ed.gx = b[0] - x; g_ed.gy = b[1] - y; dm_haptics_android_tap(); }
        ed_publish();
    } else if (act == AMOTION_EVENT_ACTION_MOVE) {
        float px[2] = {0, 0}, py[2] = {0, 0}; int got = 0;
        for (int k = 0; k < e->pointers; k++) {
            int pid = e->ptr[k].id & 31, w = pid == g_ed.ptr ? 0 : pid == g_ed.ptr2 ? 1 : -1; if (w < 0) continue;
            px[w] = e->ptr[k].x; py[w] = e->ptr[k].y; got |= 1 << w;
        }
        if (g_ed.ptr >= 0 && g_ed.bar) {   // on a button: it stays lit while the finger is on it
            if (got & 1) { int a = g_ed.prompt ? ov_ed_button_at(px[0], py[0], pr, OVE_DISCARD, 2) : ov_ed_button_at(px[0], py[0], tb, 0, OVE_N), h = a == g_ed.bdown ? a : -1;
                if (h != g_ed.held) { g_ed.held = h; ed_publish(); } }
            return;
        }
        if (g_ed.sel < 0 || g_ed.ptr < 0) return;
        if (g_ed.ptr2 >= 0 && got == 3 && g_ed.d0 > 1) ed_resize(l, g_ed.sel, g_ed.s0 * hypotf(px[0] - px[1], py[0] - py[1]) / g_ed.d0);
        else if (got & 1) ed_drag(px[0], py[0], W, H);
        else return;
        ed_publish();
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP || act == AMOTION_EVENT_ACTION_CANCEL) {
        if (id == g_ed.ptr2 && act != AMOTION_EVENT_ACTION_CANCEL) { g_ed.ptr2 = -1; atomic_fetch_add(&g_cust_ver, 1); return; }
        if (id != g_ed.ptr && act != AMOTION_EVENT_ACTION_CANCEL) return;
        int b = g_ed.bar ? g_ed.bdown : -1; if (!g_ed.bar) atomic_fetch_add(&g_cust_ver, 1);
        g_ed.ptr = g_ed.ptr2 = g_ed.bdown = g_ed.held = -1; g_ed.bar = 0;
        if (b >= 0 && b == at && act != AMOTION_EVENT_ACTION_CANCEL) ed_do(b); else ed_publish();
    }
}

// ---- text entry: the game's software keyboard (nn::swkbd, hle_swkbd.c → front_text_input), as an on-screen keyboard of the overlay ----
// The game thread that asks waits here while the player types; the game is held as by the menu and the last frame is shown with the entry's panel and keys
// (overlay_layout.h ov_kb_*, drawn by gfx_vk_present.c ov_text_panel from dm_text_entry). Touch: tap the keys. Controller: the d-pad moves the highlight,
// A presses it, B erases, + accepts, − cancels. A physical keyboard types (letters, digits, space, punctuation as ASCII, the overlay's font), Del erases,
// Enter accepts. Back cancels (the game keeps its initial text). Android's own keyboard is not used: a code-less NativeActivity's content view is no text
// editor, so the system does not show one for it, and asking for one routed the key events to it
static pthread_mutex_t g_tx_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_tx_cv = PTHREAD_COND_INITIALIZER;
static struct { char title[128], text[256]; int n, max, done, ok, sel, shift, ptr; } g_tx;
int dm_text_entry(char *title, int tcap, char *text, int xcap, int *sel, int *shift) {   // the panel's content (the present thread); 0 when no entry is open
    if (!atomic_load(&g_tx_on)) return 0;
    pthread_mutex_lock(&g_tx_mu);
    snprintf(title, (size_t)tcap, "%s", g_tx.title); snprintf(text, (size_t)xcap, "%s", g_tx.text); *sel = g_tx.sel; *shift = g_tx.shift;
    pthread_mutex_unlock(&g_tx_mu);
    return 1;
}
static void tx_changed(void) { atomic_fetch_add(&g_tx_ver, 1); dm_overlay_redraw(); }
static void tx_add(int c) {   // the caller holds g_tx_mu; a capital ends the shift, as on a phone
    if (!c || g_tx.n >= g_tx.max) return;
    g_tx.text[g_tx.n++] = (char)c; g_tx.text[g_tx.n] = 0;
    if (c >= 'A' && c <= 'Z') g_tx.shift = 0;
}
static void tx_finish(int ok);
static void tx_press(int i) {   // an on-screen key
    if (i == OVK_OK) { tx_finish(1); return; }
    pthread_mutex_lock(&g_tx_mu);
    if (i == OVK_SHIFT) g_tx.shift = !g_tx.shift;
    else if (i == OVK_SPACE) tx_add(' ');
    else if (i == OVK_DEL) { if (g_tx.n) g_tx.text[--g_tx.n] = 0; }
    else tx_add(ov_kb_char(i, g_tx.shift));
    pthread_mutex_unlock(&g_tx_mu);
    dm_haptics_android_tap(); tx_changed();
}
static int tx_char(int32_t k, int32_t meta) {   // the ASCII character of a key, 0 for none
    int sh = (meta & AMETA_SHIFT_ON) != 0;
    if (k >= AKEYCODE_A && k <= AKEYCODE_Z) return (sh ^ ((meta & AMETA_CAPS_LOCK_ON) != 0) ? 'A' : 'a') + (k - AKEYCODE_A);
    if (k >= AKEYCODE_0 && k <= AKEYCODE_9) return sh ? ")!@#$%^&*("[k - AKEYCODE_0] : '0' + (k - AKEYCODE_0);
    switch (k) {
    case AKEYCODE_SPACE: return ' ';
    case AKEYCODE_COMMA: return sh ? '<' : ','; case AKEYCODE_PERIOD: return sh ? '>' : '.'; case AKEYCODE_MINUS: return sh ? '_' : '-';
    case AKEYCODE_EQUALS: return sh ? '+' : '='; case AKEYCODE_SLASH: return sh ? '?' : '/'; case AKEYCODE_APOSTROPHE: return sh ? '"' : '\'';
    case AKEYCODE_SEMICOLON: return sh ? ':' : ';'; case AKEYCODE_AT: return '@'; case AKEYCODE_PLUS: return '+'; case AKEYCODE_STAR: return '*'; case AKEYCODE_POUND: return '#';
    case AKEYCODE_LEFT_BRACKET: return sh ? '{' : '['; case AKEYCODE_RIGHT_BRACKET: return sh ? '}' : ']';
    default: return 0;
    }
}
static void tx_finish(int ok) {
    pthread_mutex_lock(&g_tx_mu); g_tx.ok = ok; g_tx.done = 1; pthread_cond_broadcast(&g_tx_cv); pthread_mutex_unlock(&g_tx_mu);
}
static int tx_key(const dm_java_event *e) {   // every key goes to the entry while it is open
    int32_t k = e->key_code;
    if (e->key_action != AKEY_EVENT_ACTION_DOWN) return 1;
    uint64_t bit = key_bit(k);
    if (k == AKEYCODE_ENTER || k == AKEYCODE_NUMPAD_ENTER || bit == DM_BTN_PLUS) { tx_finish(1); return 1; }
    if (k == AKEYCODE_BACK || k == AKEYCODE_ESCAPE || bit == DM_BTN_MINUS) { tx_finish(0); return 1; }
    if (bit == DM_BTN_A) { int s; pthread_mutex_lock(&g_tx_mu); s = g_tx.sel; pthread_mutex_unlock(&g_tx_mu); tx_press(s); return 1; }
    pthread_mutex_lock(&g_tx_mu);
    int dx = bit == DM_BTN_LEFT ? -1 : bit == DM_BTN_RIGHT ? 1 : 0, dy = bit == DM_BTN_UP ? -1 : bit == DM_BTN_DOWN ? 1 : 0;
    if (dx || dy) g_tx.sel = ov_kb_move(g_tx.sel, dx, dy);
    else if (k == AKEYCODE_DEL || bit == DM_BTN_B) { if (g_tx.n) g_tx.text[--g_tx.n] = 0; }
    else if (bit == DM_BTN_Y) g_tx.shift = !g_tx.shift;
    else tx_add(tx_char(k, e->key_meta));
    pthread_mutex_unlock(&g_tx_mu);
    tx_changed();
    return 1;
}
static void tx_touch(const dm_java_event *e, float W, float H) {   // a key is pressed when the finger that went down on it lifts there
    int act = e->action & AMOTION_EVENT_ACTION_MASK, ai = e->action >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai;
    float p[4]; ov_menu_rect(W, H, p);
    int key = i < e->pointers ? ov_kb_at(e->ptr[i].x, e->ptr[i].y, p) : -1;
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        pthread_mutex_lock(&g_tx_mu); g_tx.ptr = key; if (key >= 0) g_tx.sel = key; pthread_mutex_unlock(&g_tx_mu);
        if (key >= 0) tx_changed();
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) {
        int down; pthread_mutex_lock(&g_tx_mu); down = g_tx.ptr; g_tx.ptr = -1; pthread_mutex_unlock(&g_tx_mu);
        if (key >= 0 && key == down) tx_press(key);
    }
}
int front_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap) {
    if (!out || out_cap <= 0) return -1;
    if ((!g_act && !g_play) || !dm_front_window()) return -1;   // the adb shell executable, or no window yet: nothing is shown
    pthread_mutex_lock(&g_tx_mu);
    const char *t = title && *title ? title : guide && *guide ? guide : sub && *sub ? sub : "Enter text";
    snprintf(g_tx.title, sizeof g_tx.title, "%s", t);
    g_tx.n = 0; g_tx.text[0] = 0;
    for (const char *s = initial ? initial : ""; *s && g_tx.n < (int)sizeof g_tx.text - 1; s++) if ((unsigned char)*s >= 32 && (unsigned char)*s < 127) g_tx.text[g_tx.n++] = *s;   // ASCII of the initial text
    g_tx.text[g_tx.n] = 0;
    g_tx.max = max_chars > 0 && max_chars < (int)sizeof g_tx.text - 1 ? max_chars : (int)sizeof g_tx.text - 1;
    if (g_tx.max > out_cap - 1) g_tx.max = out_cap - 1;
    g_tx.done = g_tx.ok = 0; g_tx.sel = 11; g_tx.shift = g_tx.n == 0; g_tx.ptr = -1;   // the highlight on q; a capital first, as on a phone
    pthread_mutex_unlock(&g_tx_mu);
    dm_input_set(0, 0, 0, 0, 0); dm_touch_set(NULL, 0); g_touch_btn = 0;   // nothing stays pressed in the game
    atomic_store(&g_tx_on, 1); hold_sync(); tx_changed();
    LOG("[text] entry open: \"%s\" (at most %d characters)", g_tx.title, g_tx.max);   // the log says the entry is up before the app is told
    dm_app_notice(DM_NOTICE_PANEL);   // the app: its drawer steps aside (the text entry is drawn under it otherwise)
    LOG("[text] the app was told (the notice goes on its own thread: the game's thread never waits for the app)");
    pthread_mutex_lock(&g_tx_mu);
    while (!g_tx.done) pthread_cond_wait(&g_tx_cv, &g_tx_mu);
    int ok = g_tx.ok; if (ok) snprintf(out, (size_t)out_cap, "%s", g_tx.text);
    pthread_mutex_unlock(&g_tx_mu);
    atomic_store(&g_tx_on, 0); hold_sync(); dm_overlay_redraw();
    LOG("[text] entry %s", ok ? "accepted" : "cancelled");
    return ok;
}

__attribute__((weak)) void dm_picture_rect(float r[4]);   // gfx_vk_present.c
static void touch_event(const dm_java_event *e) {
    ANativeWindow *w = dm_front_window(); float W = w ? (float)ANativeWindow_getWidth(w) : 1, H = w ? (float)ANativeWindow_getHeight(w) : 1;
    if (atomic_load(&g_tx_on)) { tx_touch(e, W, H); return; }   // the text entry's keys
    if (atomic_load(&g_menu)) { if (atomic_load(&g_edit)) ed_touch(e, W, H); else if (atomic_load(&g_sp_on)) sp_touch(e, W, H); else menu_touch(e, W, H); return; }
    int act = e->action & AMOTION_EVENT_ACTION_MASK, ai = e->action >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int pc = e->pointers;
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        int i = act == AMOTION_EVENT_ACTION_DOWN ? 0 : ai, id = i < pc ? e->ptr[i].id & 31 : 0;
        int c = i < pc ? ctl_at(e->ptr[i].x, e->ptr[i].y, W, H) : -1;
        g_ptr_ctl[id] = c + 1;
        if (c >= 0 && OV_CTLS[c].kind == OV_MENU) { atomic_store(&g_menu_t, mono_ns()); dm_haptics_android_tap(); menu_grab(id, &OV_CTLS[c], e->ptr[i].x, e->ptr[i].y, W, H); }
        if (!atomic_load(&g_overlay) && !atomic_load(&g_pads)) { atomic_store(&g_overlay, 1); dm_haptics_android_device_player(0, -1); }   // a touch brings the gamepad back (not over an attached controller)
    }
    uint64_t btn = 0; int32_t lx = 0, ly = 0, rx = 0, ry = 0; float kn[2][2] = {{0, 0}, {0, 0}}; int open = 0, held[2] = {0, 0};
    dm_touch t[16]; int n = 0;
    float pic[4] = {0, 0, 1, 1}; if (dm_picture_rect) dm_picture_rect(pic); if (pic[2] <= 0 || pic[3] <= 0) pic[2] = pic[3] = 1;   // gfx_vk_present.c: the picture inside the window
    for (int i = 0; i < pc; i++) {
        int id = e->ptr[i].id & 31;
        int lifted = act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_CANCEL || (act == AMOTION_EVENT_ACTION_POINTER_UP && i == ai);
        float x = e->ptr[i].x, y = e->ptr[i].y;
        int c = g_ptr_ctl[id] - 1;
        if (lifted) {
            if (c >= 0 && OV_CTLS[c].kind == OV_MENU) {   // a tap opens the menu; a drag leaves the button where it is
                int valid = atomic_exchange(&g_menu_t, 0) && dm_overlay_menu_visible();
                if (valid && id == g_drag.id && g_drag.moved) { settings_save(); float mx = 0, my = 0, ms; dm_overlay_custom(dm_overlay_layout(), c, &mx, &my, &ms); LOG("[overlay] menu button moved to %.3f, %.3f", mx, my); }
                else if (valid && act != AMOTION_EVENT_ACTION_CANCEL) {
                    if (g_play) dm_app_notice(DM_NOTICE_MENU);   // the app: the drawer opens
                    else open = 1;                              // the desktop host: its own menu
                }
                if (id == g_drag.id) g_drag.id = -1;
            }
            g_ptr_ctl[id] = 0; continue;
        }
        if (c < 0) { if (n < 16) { t[n].id = (uint32_t)id & 15; t[n].x = (x / W - pic[0]) / pic[2]; t[n].y = (y / H - pic[1]) / pic[3]; n++; } continue; }   // relative to the game's picture
        const ov_ctl *k = &OV_CTLS[c];
        if (k->kind == OV_MENU) { if (id == g_drag.id && atomic_load(&g_menu_t) && dm_overlay_menu_visible()) menu_drag(k, x, y, W, H); continue; }
        float b[4]; ov_box(k, W, H, b);
        float dx = (x - b[0]) / b[2], dy = (y - b[1]) / b[2], m = sqrtf(dx * dx + dy * dy);   // in the control's half widths (a stick's or the d-pad's radius)
        if (k->kind == OV_BUTTON) btn |= k->btn;
        else if (k->kind == OV_DPAD) {
            if (m > 0.25f) { float a = atan2f(dy, dx); int s = (int)lroundf(a / (3.14159265f / 4)) & 7;   // 8 directions, 0 = right, clockwise (y grows downward)
                static const uint64_t dir[8] = {DM_BTN_RIGHT, DM_BTN_RIGHT | DM_BTN_DOWN, DM_BTN_DOWN, DM_BTN_DOWN | DM_BTN_LEFT, DM_BTN_LEFT, DM_BTN_LEFT | DM_BTN_UP, DM_BTN_UP, DM_BTN_UP | DM_BTN_RIGHT};
                btn |= dir[s]; }
        } else {
            if (m > 1) { dx /= m; dy /= m; }
            kn[k->kind == OV_STICK_R][0] = dx; kn[k->kind == OV_STICK_R][1] = dy; held[k->kind == OV_STICK_R] = 1;   // the knob follows the finger (to the ring)
            int32_t sx = (int32_t)(dx * DM_STICK_MAX), sy = (int32_t)(-dy * DM_STICK_MAX);
            if (k->kind == OV_STICK_L) { lx = sx; ly = sy; } else { rx = sx; ry = sy; }
        }
    }
    uint64_t down = btn & ~g_touch_btn, up = g_touch_btn & ~btn; int64_t now = mono_ns(); g_touch_btn = btn;
    for (int b = 0; b < 16; b++) { if (down >> b & 1) atomic_store(&g_press_t[b], now); else if (up >> b & 1) atomic_store(&g_press_t[b], 0); }
    if (down) dm_haptics_android_tap();   // a tick for each button (or d-pad direction) the finger reaches
    for (int s = 0; s < 2; s++) for (int a = 0; a < 2; a++) atomic_store(&g_knob[s][a], (int)(kn[s][a] * 10000));
    for (int s = 0; s < 2; s++) if (!held[s]) atomic_store(&g_stick_t[s], 0); else if (!atomic_load(&g_stick_t[s])) atomic_store(&g_stick_t[s], now);
    dm_input_set(btn, lx, ly, rx, ry);
    dm_touch_set(t, n);
    if (open) menu_open(-1);
}
// Use the native input queue for both the shortcut and navigation. In
// particular, keyboard arrows in the panel must not claim player one's pad.
static int menu_keyboard(const dm_java_event *e) {
    const int ctrl = AMETA_CTRL_ON | AMETA_CTRL_LEFT_ON | AMETA_CTRL_RIGHT_ON;
    const int shift = AMETA_SHIFT_ON | AMETA_SHIFT_LEFT_ON | AMETA_SHIFT_RIGHT_ON;
    const int other = AMETA_ALT_ON | AMETA_ALT_LEFT_ON | AMETA_ALT_RIGHT_ON |
                      AMETA_META_ON | AMETA_META_LEFT_ON | AMETA_META_RIGHT_ON;
    int k = e->key_code, meta = e->key_meta;
    int first = e->key_action == AKEY_EVENT_ACTION_DOWN && e->key_repeat == 0;
    if (k == AKEYCODE_M && (meta & ctrl) && !(meta & (shift | other))) {
        if (first) {
            if (atomic_load(&g_menu)) menu_close();
            else menu_open(0);
        }
        return 1;
    }
    if (!atomic_load(&g_menu) || (e->source & AINPUT_SOURCE_KEYBOARD) != AINPUT_SOURCE_KEYBOARD ||
        (e->source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD) return 0;
    uint64_t bit;
    switch (k) {
    case AKEYCODE_DPAD_UP: case AKEYCODE_DPAD_DOWN:
    case AKEYCODE_DPAD_LEFT: case AKEYCODE_DPAD_RIGHT: bit = key_bit(k); break;
    case AKEYCODE_TAB: bit = (meta & shift) ? DM_BTN_L : DM_BTN_R; break;
    case AKEYCODE_ENTER: case AKEYCODE_NUMPAD_ENTER: case AKEYCODE_DPAD_CENTER: bit = DM_BTN_A; break;
    case AKEYCODE_ESCAPE: bit = DM_BTN_B; break;
    default: return 0;
    }
    if (first) menu_key(bit);
    return 1;
}
static int handle_event(const dm_java_event *e) {
    int32_t src = e->source, type = e->type;
    if (type == AINPUT_EVENT_TYPE_KEY) {
        if (atomic_load(&g_tx_on)) return tx_key(e);   // the text entry takes every key while it is open
        if (menu_keyboard(e)) return 1;
        int32_t k = e->key_code, down = e->key_action == AKEY_EVENT_ACTION_DOWN;
        if (k == AKEYCODE_BACK || k == AKEYCODE_BUTTON_MODE || k == AKEYCODE_MENU) {   // the menu, both ways (Back would otherwise finish the activity, and the game with it)
            if (down && e->key_repeat == 0) { if (atomic_load(&g_menu)) menu_close(); else menu_open(k == AKEYCODE_BACK ? -1 : 0); }
            return 1;
        }
        uint64_t bit = key_bit(k);
        if (!bit) {   // the rest: the system's. A controller's key nothing maps is logged once, so a new controller's menu key can be found
            static uint8_t seen[64];
            if ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD && down && k >= 0 && k < 512 && !(seen[k >> 3] >> (k & 7) & 1)) {
                seen[k >> 3] |= (uint8_t)(1 << (k & 7)); LOG("[input] controller key %d (device %d): not mapped", k, e->device); }
            return 0;
        }
        atomic_store(&g_overlay, 0); g_pad_used = 1; atomic_store(&g_pad_in, e->device); dm_haptics_android_device_player(0, e->device);   // a controller is in use: the gamepad steps aside (until a touch)
        if (atomic_load(&g_menu)) { if (down && e->key_repeat == 0) menu_key(bit); return 1; }
        if (down) g_btn |= bit; else if (e->key_action == AKEY_EVENT_ACTION_UP) g_btn &= ~bit;
        dm_pad_players(1); pad_publish(); return 1;
    }
    if (atomic_load(&g_tx_on) && ((src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK || (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD)) return 1;   // sticks: not for the text entry
    if ((src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK || (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD) {
        g_pad_used = 1; atomic_store(&g_pad_in, e->device); dm_haptics_android_device_player(0, e->device);
        if (atomic_load(&g_menu)) {   // the hat moves the selection
            static float hx, hy; float x = e->axis[6], y = e->axis[7];
            if (y < -0.5f && hy >= -0.5f) menu_key(DM_BTN_UP); else if (y > 0.5f && hy <= 0.5f) menu_key(DM_BTN_DOWN);
            if (x < -0.5f && hx >= -0.5f) menu_key(DM_BTN_LEFT); else if (x > 0.5f && hx <= 0.5f) menu_key(DM_BTN_RIGHT);
            hx = x; hy = y; return 1;
        }
        g_ax[0] = e->axis[0]; g_ax[1] = e->axis[1];
        g_ax[2] = e->axis[2]; g_ax[3] = e->axis[3];
        g_ax[4] = e->axis[4]; g_ax[5] = e->axis[5];
        g_ax[6] = e->axis[6]; g_ax[7] = e->axis[7];
        if (g_ax[4] == 0) g_ax[4] = e->axis[8]; if (g_ax[5] == 0) g_ax[5] = e->axis[9];
        dm_pad_players(1); pad_publish(); return 1;
    }
    if ((src & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN) { touch_event(e); return 1; }
    return 0;
}
// The NativeActivity path's translation (jni_android.h): one of the input queue's events into the shared shape
// the handlers read, so they are the same for this and the player's Java-fed snapshots. A motion event carries
// every pointer's place and, from a controller, the ten axes (BRAKE and GAS last, the trigger fallback's source)
static int java_event_from_input(AInputEvent *e, dm_java_event *j) {
    memset(j, 0, sizeof *j);
    j->type = AInputEvent_getType(e); j->source = AInputEvent_getSource(e); j->device = AInputEvent_getDeviceId(e);
    if (j->type == AINPUT_EVENT_TYPE_KEY) {
        j->key_code = AKeyEvent_getKeyCode(e); j->key_action = AKeyEvent_getAction(e);
        j->key_meta = AKeyEvent_getMetaState(e); j->key_repeat = AKeyEvent_getRepeatCount(e);
        return 1;
    }
    if (j->type != AINPUT_EVENT_TYPE_MOTION) return 0;
    j->action = AMotionEvent_getAction(e);
    int32_t pc = AMotionEvent_getPointerCount(e); if (pc > 16) pc = 16;
    j->pointers = pc;
    for (int32_t i = 0; i < pc; i++) { j->ptr[i].id = AMotionEvent_getPointerId(e, (size_t)i); j->ptr[i].x = AMotionEvent_getX(e, (size_t)i); j->ptr[i].y = AMotionEvent_getY(e, (size_t)i); }
    if ((j->source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK || (j->source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD) {
        static const int32_t ax[10] = {AMOTION_EVENT_AXIS_X, AMOTION_EVENT_AXIS_Y, AMOTION_EVENT_AXIS_Z, AMOTION_EVENT_AXIS_RZ,
                                       AMOTION_EVENT_AXIS_LTRIGGER, AMOTION_EVENT_AXIS_RTRIGGER, AMOTION_EVENT_AXIS_HAT_X, AMOTION_EVENT_AXIS_HAT_Y,
                                       AMOTION_EVENT_AXIS_BRAKE, AMOTION_EVENT_AXIS_GAS};
        for (int i = 0; i < 10; i++) j->axis[i] = AMotionEvent_getAxisValue(e, ax[i], 0);
    }
    return 1;
}
int dm_java_input(const dm_java_event *e) { return handle_event(e); }
static int on_input(int fd, int events, void *data) {
    (void)fd; (void)events;
    AInputQueue *queue = data;
    AInputEvent *event;
    dm_java_event snapshot;
    pthread_mutex_lock(&g_input_queue_mu);
    uint64_t generation = g_queue_generation;
    while (queue == g_queue && generation == g_queue_generation && AInputQueue_getEvent(queue, &event) >= 0) {
        // Copy before releasing the queue lock. Dispatch can open a dialog or
        // wait on graphics, so the Activity must be able to destroy this queue.
        int translated = java_event_from_input(event, &snapshot);
        pthread_mutex_unlock(&g_input_queue_mu);
        int handled = translated && handle_event(&snapshot);
        pthread_mutex_lock(&g_input_queue_mu);
        if (generation == g_queue_generation)
            AInputQueue_finishEvent(queue, event, handled);
    }
    pthread_mutex_unlock(&g_input_queue_mu);
    return 1;
}
// ---- shaking the device: the controller is shaken (DM_BTN_SHAKE: its six-axis sensor, hle_hid.c; Super Mario Odyssey's cap throw), as the iOS front end does with the phone ----
// The accelerometer at 60 Hz on the input thread's looper (no permission needed): gravity is followed by a slow low-pass (about 0.8 s), and a sample whose acceleration beyond it
// exceeds DM_SHAKE_G (1.5 G by default; env.txt overrides) is a hit. The controller is shaken until 120 ms after the last hit: a flick is one shake (the host finishes it as a whole
// cycle) and shaking on keeps it going. It goes through player 1's controller path, so it adds to the on-screen gamepad and a controller alike. Off while the app is in the background
static ASensorEventQueue *g_sq; static const ASensor *g_accel;
static void shake_sensor(int on) {
    if (!g_sq || !g_accel) return;
    // the rate goes with the registration: enableSensor + setEventRate left it at the default 200 ms on the Y700 (dumpsys sensorservice), too slow for a flick
    if (on) ASensorEventQueue_registerSensor(g_sq, g_accel, 16667, 0); else ASensorEventQueue_disableSensor(g_sq, g_accel);
}
static int on_sensor(int fd, int events, void *data) {
    (void)fd; (void)events; (void)data;
    static double thr, gx, gy, gz, peak; static int64_t last = -1; static int init;
    if (!thr) { const char *e = getenv("DM_SHAKE_G"); thr = e && atof(e) > 0 ? atof(e) : 1.5; }
    ASensorEvent ev[16]; ssize_t n;
    while ((n = ASensorEventQueue_getEvents(g_sq, ev, 16)) > 0) for (ssize_t i = 0; i < n; i++) {
        if (ev[i].type != ASENSOR_TYPE_ACCELEROMETER) continue;
        double x = ev[i].acceleration.x / ASENSOR_STANDARD_GRAVITY, y = ev[i].acceleration.y / ASENSOR_STANDARD_GRAVITY, z = ev[i].acceleration.z / ASENSOR_STANDARD_GRAVITY;
        if (!init) { gx = x; gy = y; gz = z; init = 1; }
        double dx = x - gx, dy = y - gy, dz = z - gz, g = sqrt(dx * dx + dy * dy + dz * dz);
        gx += (x - gx) * 0.02; gy += (y - gy) * 0.02; gz += (z - gz) * 0.02;
        if (g > thr) { if (last < 0) peak = 0; last = ev[i].timestamp; peak = fmax(peak, g); }
        int on = last >= 0 && ev[i].timestamp - last < 120000000;
        if (!on && last >= 0) { LOG("front end: device shaken (peak %.1f G)", peak); last = -1; }
        uint64_t want = on ? DM_BTN_SHAKE : 0;
        if (want != g_shake_btn) { g_shake_btn = want; pad_publish(); }
    }
    return 1;
}
static void shake_start(void) {
    ASensorManager *m = ASensorManager_getInstanceForPackage(NULL);
    g_accel = m ? ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_ACCELEROMETER) : NULL;
    if (!g_accel) { LOG("front end: no accelerometer, shaking the device does nothing"); return; }
    g_sq = ASensorManager_createEventQueue(m, g_ilooper, 2, on_sensor, NULL);
    const char *e = getenv("DM_SHAKE_G");
    LOG("front end: shaking the device shakes the controller (threshold %.2f G)", e && atof(e) > 0 ? atof(e) : 1.5);
    shake_sensor(!atomic_load(&g_bg));
}
static void input_publish_looper(ALooper *looper) {
    pthread_mutex_lock(&g_input_queue_mu);
    g_ilooper = looper;
    if (g_queue) AInputQueue_attachLooper(g_queue, looper, 1, on_input, g_queue);
    pthread_mutex_unlock(&g_input_queue_mu);
}

static void *input_thread(void *a) {
    (void)a;
    crash_thread_init();
    ALooper *looper = ALooper_prepare(0);
    if (!looper) { LOG("[RED] [input] cannot prepare the input looper"); return NULL; }
    input_publish_looper(looper);
    shake_start();
    for (;;) ALooper_pollOnce(-1, NULL, NULL, NULL);
    return NULL;
}

static void on_queue_created(ANativeActivity *a, AInputQueue *q) {
    (void)a;
    // NativeActivity can call this on the UI thread while Java is still
    // verifying the companion pack. That completion starts the input thread.
    pthread_mutex_lock(&g_input_queue_mu);
    if (g_queue != q) {
        if (g_queue && g_ilooper) AInputQueue_detachLooper(g_queue);
        g_queue = q;
        ++g_queue_generation;
        if (g_ilooper) AInputQueue_attachLooper(q, g_ilooper, 1, on_input, q);
    }
    pthread_mutex_unlock(&g_input_queue_mu);
}

static void on_queue_destroyed(ANativeActivity *a, AInputQueue *q) {
    (void)a;
    pthread_mutex_lock(&g_input_queue_mu);
    if (g_queue == q) {
        if (g_ilooper) AInputQueue_detachLooper(q);
        g_queue = NULL;
        ++g_queue_generation;
    }
    pthread_mutex_unlock(&g_input_queue_mu);
}

// ---- the host ----
int main(int argc, char **argv);   // dm/host/main.c
static void *host_thread(void *a) {
    (void)a; crash_thread_init();
    char mods[600]; snprintf(mods, sizeof mods, "%s/mods", g_root);
    char *argv[] = {"dmhost", mods, NULL};
    atomic_store(&g_running, 1);
    int rc = main(2, argv);
    LOG("host returned %d", rc);
    _exit(rc);
}
static void env_file(const char *path) {   // KEY=VALUE per line (# comments): switches without rebuilding, as the iOS app's Documents/env.txt
    FILE *f = fopen(path, "r"); char line[1024];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *e = line + strlen(line); while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '='); if (!eq) continue; *eq = 0;
        const char *value = eq + 1; char resolved[800];
        // Standalone APK packs use paths relative to the extracted private data root, never the build machine's path.
        if ((!strcmp(line, "DM_AOC_DIR") || !strcmp(line, "DM_SYSDATA") || !strcmp(line, "DM_SHARED_FONT") || !strcmp(line, "DM_SHARED_FONT_EXT") || !strcmp(line, "DM_ROMFS"))
            && value[0] && value[0] != '/') {
            snprintf(resolved, sizeof resolved, "%s/%s", g_root, value); value = resolved;
        }
        setenv(line, value, 1);
    }
    fclose(f);
}
__attribute__((visibility("default"))) void ANativeActivity_onCreate(ANativeActivity *act, void *saved, size_t saved_size) {
    (void)saved; (void)saved_size;
    // A configuration change may replace the Activity in this game process.
    g_display_window = g_display_resumed = 0;
    display_stop();
    g_act = act;
    refresh_menu_display(act);
    { AConfiguration *cfg = AConfiguration_new(); AConfiguration_fromAssetManager(cfg, act->assetManager); g_dpi = AConfiguration_getDensity(cfg); AConfiguration_delete(cfg); }
    act->callbacks->onNativeWindowCreated = on_window_created; act->callbacks->onNativeWindowDestroyed = on_window_destroyed;
    act->callbacks->onNativeWindowResized = on_window_changed;
    act->callbacks->onNativeWindowRedrawNeeded = on_window_changed;
    act->callbacks->onConfigurationChanged = refresh_menu_display;
    act->callbacks->onInputQueueCreated = on_queue_created; act->callbacks->onInputQueueDestroyed = on_queue_destroyed;
    act->callbacks->onPause = on_pause; act->callbacks->onResume = on_resume; act->callbacks->onWindowFocusChanged = on_window_focus; act->callbacks->onDestroy = on_destroy;
    ANativeActivity_setWindowFlags(act, AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN, 0);
    static int started; if (started++) return;   // a second onCreate (configuration change) keeps the running game
    if (!data_setup(act)) return;   // the player has to give the access and pick the folder: the game waits for it
    host_start(act);
}

// ---- the host's notices to the app (the player): the menu button was tapped, or one of the host's panels is up ----
// The drawer's state is the app's own (GameActivity), so the host tells it what happened: the player tapped the menu button (the drawer opens), or the
// host opened one of its panels (the app closes the drawer, so a panel is never hidden under it). The Activity goes into a global reference (the
// haptics' pattern).
// The notice goes on a thread of its own: it is a JNI call into the Activity, and the caller's thread must never wait for the app (the game's thread
// blocked there once, and the game froze with no keyboard). The haptics' pattern again: a thread that attaches to the Java VM and does the work.
static JavaVM *g_app_vm; static jobject g_app_act; static jmethodID g_app_notice;
#define NOTICE_Q 8
static pthread_mutex_t g_notice_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_notice_cv = PTHREAD_COND_INITIALIZER;
static int g_notice_q[NOTICE_Q], g_notice_n;
static void *notice_thread(void *a) {
    (void)a; crash_thread_init();
    JNIEnv *E = NULL;
    if ((*g_app_vm)->AttachCurrentThread(g_app_vm, &E, NULL) != JNI_OK) { LOG("[RED] [app] cannot attach to the Java VM: the notices are lost"); return NULL; }
    for (;;) {
        pthread_mutex_lock(&g_notice_mu);
        while (!g_notice_n) pthread_cond_wait(&g_notice_cv, &g_notice_mu);
        int what = g_notice_q[0];
        for (int i = 1; i < g_notice_n; i++) g_notice_q[i - 1] = g_notice_q[i];
        g_notice_n--;
        pthread_mutex_unlock(&g_notice_mu);
        (*E)->CallVoidMethod(E, g_app_act, g_app_notice, (jint)what);
        if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] [app] the notice (%d) failed", what); }
    }
    return NULL;
}
void dm_app_notice(int what) {
    if (!g_app_vm || !g_app_act || !g_app_notice) return;
    pthread_mutex_lock(&g_notice_mu);
    if (g_notice_n == NOTICE_Q) { memmove(g_notice_q, g_notice_q + 1, (NOTICE_Q - 1) * sizeof(int)); g_notice_n--; LOG("[RED] [app] the notice queue is full: the oldest notice is dropped"); }
    g_notice_q[g_notice_n++] = what;
    pthread_cond_signal(&g_notice_cv);
    pthread_mutex_unlock(&g_notice_mu);
}
static void app_notice_keep(JNIEnv *E, JavaVM *vm, jobject act) {   // the start call runs on Java's thread: the Activity and its method are looked up here
    g_app_vm = vm;
    g_app_act = (*E)->NewGlobalRef(E, act);
    jclass c = (*E)->GetObjectClass(E, act);
    g_app_notice = c ? (*E)->GetMethodID(E, c, "onHostNotice", "(I)V") : NULL;
    if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); g_app_notice = NULL; }   // an older app has no such method
    if (!g_app_act || !g_app_notice) {
        LOG("[RED] [app] cannot reach the Activity: the host's notices are lost");
        if (g_app_act) { (*E)->DeleteGlobalRef(E, g_app_act); g_app_act = NULL; }
        g_app_notice = NULL;
    }
    static int started;
    if (!started && g_app_act && g_app_notice) {   // the notices go on a thread of their own (dm_app_notice)
        started = 1; pthread_t t; if (!pthread_create(&t, NULL, notice_thread, NULL)) pthread_detach(t);
    }
}

// Standalone APK's signed FPS preference, applied before loading settings.
// A player's previously selected live rate remains authoritative.
static void apply_fps_update(AAssetManager *mgr) {
    if (!mgr) return;
    AAsset *asset = AAssetManager_open(mgr, "nx2a-fps60", AASSET_MODE_BUFFER);
    if (!asset) return;
    char mode[32] = {0};
    off_t len = AAsset_getLength(asset);
    int valid = len > 0 && len < (off_t)sizeof mode &&
        AAsset_read(asset, mode, (size_t)len) == len && strlen(mode) == (size_t)len;
    AAsset_close(asset);
    if (valid && !strcmp(mode, "ceiling")) {
        setenv("DM_FPS_CEILING", "0", 1); setenv("DM_ADAPTIVE_FPS", "0", 1);
    } else if (valid && (!strcmp(mode, "target") || !strcmp(mode, "target-display"))) {
        setenv("DM_FPS_TARGET", "60", 1); setenv("DM_ADAPTIVE_FPS", "0", 1);
        if (!strcmp(mode, "target-display")) setenv("DM_PRESENT_INTERVAL", "display", 1);
    } else {
        LOG("[RED] [fps] invalid FPS update asset ignored");
        return;
    }
    LOG("FPS update asset: %s", mode);
}
static int jni_has_driver_recovery(JNIEnv *env, jobject activity) {
    if (!env || !activity) return 0;
    jclass clazz = (*env)->GetObjectClass(env, activity);
    jmethodID method = clazz ? (*env)->GetMethodID(env, clazz, "hasVulkanRecoveryLauncher", "()Z") : NULL;
    jboolean available = method ? (*env)->CallBooleanMethod(env, activity, method) : JNI_FALSE;
    if (clazz) (*env)->DeleteLocalRef(env, clazz);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return 0;
    }
    return available == JNI_TRUE;
}

static void host_start_common(JNIEnv *E, JavaVM *vm, jobject actctx, const char *internal) {
    if (g_host_up) return;   // the dialog's thread and the resume can both get here
    crash_install();   // the signal handlers: the Android host has no main.c to install them, so a crash here used to kill the game silently
    char p[700], q[720];
    // Preserve the previous three runs, even if a crash is followed by a
    // restart before the player exports the diagnostic ZIP.
    char hist2[720], hist3[720], prev[720];
    snprintf(hist2, sizeof hist2, "%s/log.prev.2.txt", g_root);
    snprintf(hist3, sizeof hist3, "%s/log.prev.3.txt", g_root);
    snprintf(prev, sizeof prev, "%s/log.prev.txt", g_root);
    rename(hist2, hist3); rename(prev, hist2);
    snprintf(p, sizeof p, "%s/log.txt", g_root); rename(p, prev);
    if (!freopen(p, "w", stderr)) __android_log_print(ANDROID_LOG_ERROR, "dmhost", "cannot write %s", p);
    setvbuf(stderr, NULL, _IOLBF, 0);
    { void dm_vk_diag_async_start(void); dm_vk_diag_async_start(); }
    unsigned stale_capture_failures=vk_diag_rotate_session(g_root);
    if (stale_capture_failures) LOG("[RED] [diagnostics] could not separate %u prior capture files",stale_capture_failures);
    dm_crash_trace_start(g_root);
    setenv("DM_ROOT", g_root, 1);
    snprintf(p, sizeof p, "%s/RomFS", g_root); setenv("DM_ROMFS", p, 0);
    // the player's games share the app's one internal folder: the title id (dm_java_start's DM_GAME_ID) keeps
    // the saves and the temp apart; the PC flow's APK has its own folder per game, so it carries no suffix
    const char *gid = getenv("DM_GAME_ID"); char sub[80] = "";
    if (gid && gid[0] && strlen(gid) < sizeof sub - 2) snprintf(sub, sizeof sub, "/%s", gid);
    snprintf(p, sizeof p, "%s/save", internal); mkdir(p, 0700); snprintf(q, sizeof q, "%s%s", p, sub); mkdir(q, 0700); setenv("DM_SAVE", q, 0);
    snprintf(p, sizeof p, "%s/temp", internal); mkdir(p, 0700); snprintf(q, sizeof q, "%s%s", p, sub); mkdir(q, 0700); setenv("DM_TEMP", q, 0);
    // An embedded or companion APK update replaces the game data directory.
    // Standalone APKs have a private files directory for this one game.
    if (!sub[0] && snprintf(p, sizeof p, "%s/vulkan-cache", internal) < (int)sizeof p &&
        (mkdir(p, 0700) == 0 || errno == EEXIST))
        setenv("DM_VK_PCACHE_DIR", p, 1);
    snprintf(p, sizeof p, "%s/shaders.dmsv", g_root); setenv("DM_VK_SHADERS", p, 0);
    // A runtime-only update retains the pack; apply the current compiled
    // profile fallback before loading explicit env.txt overrides.
#ifdef DM_ANDROID_ASYNC_PIPE_DEFAULT
    if (!g_play) setenv("DM_VK_ASYNC_PIPE", DM_ANDROID_ASYNC_PIPE_DEFAULT, 0);
#endif
#ifdef DM_ANDROID_RADV_BC4_DCC_COMPAT_DEFAULT
    if (!g_play) setenv("DM_RADV_BC4_DCC_COMPAT", DM_ANDROID_RADV_BC4_DCC_COMPAT_DEFAULT, 0);
#endif
#ifdef DM_ANDROID_NATIVE_FIFO_RECOVERY_DEFAULT
    if (!g_play) setenv("DM_VK_NATIVE_FIFO_RECOVERY", DM_ANDROID_NATIVE_FIFO_RECOVERY_DEFAULT, 0);
#endif
#ifdef DM_ANDROID_MINIMAL_BACK_DEFAULT
    if (!g_play) setenv("DM_VK_MINIMAL_BACK", DM_ANDROID_MINIMAL_BACK_DEFAULT, 0);
#endif
#ifdef DM_ANDROID_RADV_TAIL_BATCH_DEFAULT
    if (!g_play) setenv("DM_VK_RADV_TAIL_BATCH", DM_ANDROID_RADV_TAIL_BATCH_DEFAULT, 0);
#endif
    snprintf(p, sizeof p, "%s/env.txt", g_root); env_file(p);
    if (!g_play && g_act) apply_fps_update(g_act->assetManager);
    // The per-game private selection wins over the immutable original pack.
    // Never apply it to the shared in-app player or change a live VkDevice.
    if (!sub[0] && !g_play) {
        snprintf(g_settings_file, sizeof g_settings_file, "%s/player-settings.txt", internal);
        char selected[1024];
        int configured;
        int selection = dm_driver_selection(internal, selected, sizeof selected, &configured);
        int recovery_available = configured && jni_has_driver_recovery(E, actctx);
        if (recovery_available && selection == DM_DRIVER_INVALID) {
            // The Java launcher normally catches this. Do not substitute a
            // different driver if the file disappears after the handoff.
            LOG("[RED] [driver] Selected Vulkan driver changed during launch; reopen the game for recovery");
            g_quit = 1;
            return;
        }
        if (selection == DM_DRIVER_CUSTOM) setenv("DM_VK_DRIVER", selected, 1);
        else if (selection == DM_DRIVER_SYSTEM || selection == DM_DRIVER_INVALID) unsetenv("DM_VK_DRIVER");
        if (recovery_available) {
            const char *choice = selection == DM_DRIVER_CUSTOM ? selected + strlen(internal) + 1 :
                selection == DM_DRIVER_SYSTEM ? "system" : "apk-default";
            setenv("DM_STANDALONE_DRIVER_CHOICE", choice, 1);
            setenv("DM_STANDALONE_DRIVER_CONFIG", internal, 1);
            LOG("[driver] Runtime selection: %s", choice);
        }
    }
    tune_ffrs_s25fe_radv();
    char radv_model[PROP_VALUE_MAX] = {0};
    __system_property_get("ro.product.model", radv_model);
    unsigned recommended = radv_test_profile(getenv("DM_RADV_BC4_DCC_COMPAT"), radv_model, getenv("DM_VK_DRIVER"));
    unsigned requested = radv_test_load_default(g_root, recommended);
    atomic_store(&g_radv_pending, requested);
    atomic_store(&g_radv_applied, radv_test_apply_mask(requested));
    radv_startup_inputs_take();
    if (recommended) LOG("[profile] S25 FE/RADV: recommended BC4/BC3 and DCC-off mask=%u selected=%u", recommended, requested);
    if (radv_test_driver(getenv("DM_VK_DRIVER"))) radv_test_report(stderr);
    // User-supplied Lossless.dll may live alongside imported game data.
    // Do not bundle copyrighted DLLs without the user's own provided file.
    if (!getenv("DM_LSFG_DLL") || !*getenv("DM_LSFG_DLL")) {
        snprintf(p, sizeof p, "%s/Lossless.dll", g_root);
        if (access(p, R_OK) == 0) setenv("DM_LSFG_DLL", p, 1);
    }
    // the save manager's requests (saves_android.c), before the host mounts the save: an import chosen in the menu or pushed by porter, an export porter asks for
    if (dm_saves_start(g_root)) { LOG("[saves] the request asked the app to end: the game is not started"); g_quit = 1; return; }
    settings_load(); fg_apply(); dm_haptics_android_start(E, vm, actctx, atomic_load(&g_set_rumble));
    { pthread_t w; if (!pthread_create(&w, NULL, pad_watch, vm)) pthread_detach(w); }
    LOG("NX2A host on Android: files %s, saves %s", g_root, internal);
    pthread_t t;
    if (pthread_create(&t, NULL, input_thread, NULL)) LOG("[RED] [input] cannot start the input thread");
    else pthread_detach(t);
    // The game's main thread: a 16 MB stack mapped here and handed over whole (pthread_attr_setstack), so the range pthread_getattr_np reports, which
    // svcQueryMemory gives the game as its main thread stack (hle_svc.c), is exactly mapped memory: IL2CPP's garbage collector scans that range from
    // its bottom, and with bionic's own stack the bottom of the reported range was not readable (SIGSEGV at main+0x2a59b4). A guard page sits below it.
    size_t ssz = 16 << 20, guard = 64 << 10;
    uint8_t *stk = mmap(NULL, ssz + guard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    pthread_attr_t at; pthread_attr_init(&at);
    if (stk != MAP_FAILED) { mprotect(stk, guard, PROT_NONE); pthread_attr_setstack(&at, stk + guard, ssz); } else pthread_attr_setstacksize(&at, ssz);
    if (pthread_create(&t, &at, host_thread, NULL)) LOG("[RED] cannot start the host thread"); else pthread_detach(t);
    pthread_attr_destroy(&at);
    g_host_up = 1;
}

static void host_start(ANativeActivity *act) {
    if (g_host_up) return;   // the dialog's thread and the resume can both get here
#ifdef DM_RELEASE
    unsetenv("DM_CTL");   // a release APK takes no remote key presses (the control file is a development tool)
#endif
    snprintf(g_root, sizeof g_root, "%s", g_data_dir[0] ? g_data_dir : (act->externalDataPath ? act->externalDataPath : act->internalDataPath));
    host_start_common(act->env, act->vm, act->clazz, act->internalDataPath);
}

__attribute__((visibility("default"))) JNIEXPORT jstring JNICALL
Java_org_nx2a_GameActivity_activeVulkanDriver(JNIEnv *E, jclass cls) {
    (void)cls;
    return (*E)->NewStringUTF(E, dm_vk_driver_status());
}

// The Java bootstrap calls this after its worker has verified and extracted the embedded pack.
// NativeActivity's onCreate/onResume may have arrived earlier and deliberately deferred startup.
__attribute__((visibility("default"))) JNIEXPORT void JNICALL
Java_org_nx2a_GameActivity_embeddedPackReady(JNIEnv *E, jclass cls) {
    (void)E; (void)cls;
    ANativeActivity *act = g_act;
    if (!act || g_host_up) return;
    atomic_store(&g_java_pack_ready, 1);
    if (data_setup(act)) host_start(act);
}

JNIEXPORT jboolean JNICALL Java_org_nx2a_GameActivity_legacyFolderReady(JNIEnv *env, jclass clazz, jstring folder) {
    (void)clazz;
    if (!g_act || !folder || g_host_up) return JNI_FALSE;
    const char *path = (*env)->GetStringUTFChars(env, folder, NULL);
    if (!path) return JNI_FALSE;
    int ok = path[0] == '/' && strlen(path) < sizeof g_data_dir && !strchr(path, '\n') &&
        !strchr(path, '\r') && data_dir_valid(path) && data_dir_save(g_act, path);
    if (ok) snprintf(g_data_dir, sizeof g_data_dir, "%s", path);
    (*env)->ReleaseStringUTFChars(env, folder, path);
    if (ok) host_start(g_act);
    return ok ? JNI_TRUE : JNI_FALSE;
}

// Validated zero-copy companion folder: Java checks the signed APK's expected
// manifest SHA-256 and confirms raw filesystem read/write access before passing
// the path here. Other devices use SAF import into the private data directory.
__attribute__((visibility("default"))) JNIEXPORT jboolean JNICALL
Java_org_nx2a_GameActivity_companionPackReady(JNIEnv *E, jclass cls, jstring path) {
    (void)cls;
    ANativeActivity *act = g_act;
    if (!act || !path) return JNI_FALSE;
    const char *dir = (*E)->GetStringUTFChars(E, path, NULL);
    if (!dir) return JNI_FALSE;
    int valid = dir[0] == '/' && strlen(dir) < sizeof g_data_dir && data_dir_valid(dir);
    if (valid) snprintf(g_data_dir, sizeof g_data_dir, "%s", dir);
    (*E)->ReleaseStringUTFChars(E, path, dir);
    if (!valid) return JNI_FALSE;
    atomic_store(&g_java_pack_ready, 1);
    if (!g_host_up && data_setup(act)) host_start(act);
    if (g_host_up) return JNI_TRUE;
    atomic_store(&g_java_pack_ready, 0);
    g_data_dir[0] = 0;
    return JNI_FALSE;
}

void dm_fg_retry(void);
__attribute__((visibility("default"))) JNIEXPORT void JNICALL
Java_org_nx2a_GameActivity_losslessDllReady(JNIEnv *E, jclass cls, jstring path) {
    (void)cls;
    if (!path) return;
    const char *f = (*E)->GetStringUTFChars(E, path, NULL);
    if (!f) return;
    // Only accept the app-private file created by the chooser.
    const char *internal = g_act ? g_act->internalDataPath : NULL;
    size_t prefix = internal ? strlen(internal) : 0;
    if (prefix && !strncmp(f, internal, prefix) && f[prefix] == '/' &&
            strstr(f + prefix, "/nx2a-data/Lossless.dll") &&
            access(f, R_OK) == 0) {
        setenv("DM_LSFG_DLL", f, 1);
        dm_fg_retry(); // clear an earlier missing-DLL error on the present thread
        atomic_store(&g_set_fg, 1);
        fg_apply();
        dm_overlay_redraw();
        LOG("[fg] user supplied Lossless.dll; frame generation enabled");
    } else LOG("[RED] [fg] invalid Lossless.dll import path");
    (*E)->ReleaseStringUTFChars(E, path, f);
}

// Save documents use Android's SAF picker: the user selects the destination/source URI in Java.
// The native snapshot is always taken on Java's worker thread, after a destination is selected.
// Existing porter/ADB folder exports remain supported separately.
__attribute__((visibility("default"))) JNIEXPORT jstring JNICALL
Java_org_nx2a_GameActivity_saveArchiveRoot(JNIEnv *E, jclass cls) {
    (void)cls;
    const char *root = dm_saves_dir();
    return (*E)->NewStringUTF(E, root ? root : "");
}
__attribute__((visibility("default"))) JNIEXPORT jstring JNICALL
Java_org_nx2a_GameActivity_saveTitleId(JNIEnv *E, jclass cls) {
    (void)cls;
    return (*E)->NewStringUTF(E, DM_GAME_ID);
}
__attribute__((visibility("default"))) JNIEXPORT jstring JNICALL
Java_org_nx2a_GameActivity_saveExportSnapshot(JNIEnv *E, jclass cls) {
    (void)cls;
    char name[64] = "", err[600] = "";
    atomic_store(&g_sv_st, OVX_BUSY);
    dm_overlay_redraw();
    int rc = dm_saves_export("", name, sizeof name, err, sizeof err);
    char answer[610];
    snprintf(answer, sizeof answer, "%s%s", rc ? "!" : "", rc ? err : name);
    return (*E)->NewStringUTF(E, answer);
}
__attribute__((visibility("default"))) JNIEXPORT void JNICALL
Java_org_nx2a_GameActivity_saveExportStatus(JNIEnv *E, jclass cls, jboolean success, jstring message) {
    (void)cls;
    const char *msg = message ? (*E)->GetStringUTFChars(E, message, NULL) : NULL;
    pthread_mutex_lock(&g_sp_mu);
    snprintf(g_sv_note, sizeof g_sv_note, "%s", msg ? msg : (success ? "Saved ZIP" : "Export failed"));
    pthread_mutex_unlock(&g_sp_mu);
    if (msg) (*E)->ReleaseStringUTFChars(E, message, msg);
    atomic_store(&g_sv_st, success ? OVX_DONE : OVX_FAILED);
    atomic_fetch_add(&g_sv_n, 1);
    dm_overlay_redraw();
}
__attribute__((visibility("default"))) JNIEXPORT jboolean JNICALL
Java_org_nx2a_GameActivity_saveImportStage(JNIEnv *E, jclass cls, jstring name) {
    (void)cls;
    if (!name) return JNI_FALSE;
    const char *n = (*E)->GetStringUTFChars(E, name, NULL);
    if (!n) return JNI_FALSE;
    int valid = n[0] && n[0] != '.' && !strchr(n, '/') && !strchr(n, '\\') && strlen(n) < 64;
    int ok = valid && !dm_saves_request_import(n);
    (*E)->ReleaseStringUTFChars(E, name, n);
    return ok ? JNI_TRUE : JNI_FALSE;
}

// the player's start (jni_android.h): what the NativeActivity's onCreate and onResume would have done, with the
// paths given instead of discovered — the app has made the pack and knows where everything is. The Context (the
// GameActivity) reaches the haptics as a local reference: the start call runs on Java's thread, dm_haptics_android_start globals it
int dm_java_start(const char *pack, const char *internal, const char *title_id, int dpi, JNIEnv *E, jobject ctx) {
    if (g_host_up) return 1;
    JavaVM *vm = NULL; if (E) (*E)->GetJavaVM(E, &vm);
    g_play = 1; g_dpi = dpi;
    atomic_store(&g_pad_app, 1);   // the app draws the pad (dm_pad_layout_json/dm_pad_state_json); the host keeps the hit test only
    if (title_id && title_id[0]) setenv("DM_GAME_ID", title_id, 1);
    snprintf(g_data_dir, sizeof g_data_dir, "%s", pack);
    snprintf(g_root, sizeof g_root, "%s", pack);
    // the player's control file lives in the app's private folder: only the app can write it, so the drawer's
    // live switches (DM_LSFG* and friends) work in release builds too, with no adb key presses reachable
    { char ctl[700]; snprintf(ctl, sizeof ctl, "%s/ctl-%s.txt", internal, title_id && title_id[0] ? title_id : "game"); setenv("DM_CTL", ctl, 1); }
    if (E && vm && ctx) app_notice_keep(E, vm, ctx);   // the host's notices to the app (the Activity keeps the drawer's state)
    host_start_common(E, vm, ctx, internal);
    return g_quit ? 0 : 1;
}
