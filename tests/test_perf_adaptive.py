"""Exercise the Android adaptive controller's recovery using its actual C code."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SOURCE = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/perf_android.c'


class AdaptiveFrameRate(unittest.TestCase):
    def test_downshift_veto_allows_median_recovery(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is required')
        src = SOURCE.read_text(encoding='utf-8')
        controller = src[src.index('static const int64_t STEPS[]'):src.index('// hle_nvn.c, the first acquire')]
        hint, shown = controller.index('// The frame\'s work to the CPU hint'), controller.index('// The frames\' time on screen')
        controller = controller[:hint] + controller[shown:]   # without hint_report: the Android hint API (H, g_hint), called only from dm_perf_frame
        controller = controller.replace('__attribute__((weak)) int dm_graphics_target_fps(void) { return 0; }',
            'static int graphics_target; int dm_graphics_target_fps(void) { return graphics_target; }')
        controller = controller.replace('__attribute__((weak)) uint64_t dm_nvn_interval_changes(void) { return 0; }',
            'static uint64_t interval_changes; uint64_t dm_nvn_interval_changes(void) { return interval_changes; }')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
#ifdef _WIN32  // MinGW (the Windows release runner) has no setenv; "NAME=" removes the variable
static int setenv(const char *k, const char *v, int o) { char s[256]; (void)o; snprintf(s, sizeof s, "%s=%s", k, v); return _putenv(s); }
static int unsetenv(const char *k) { char s[256]; snprintf(s, sizeof s, "%s=", k); return _putenv(s); }
#endif
''' + controller + r'''
static int64_t mixed_work(int i) { return i % 64 < 48 ? 15000000 : 27000000; }
// The policy's cache is refreshed every 30th call (the presenting thread reads the environment that often, not every frame):
// the test sets the environment and then lets the cache catch up.
static void policy_refresh(void) { for (int i = 0; i < 30; i++) game_mode_sync(); }
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    int median = strcmp(mode, "median") == 0;
    unsetenv("DM_FPS_PIN"); unsetenv("DM_ADAPTIVE_FPS");
    if (median) setenv("DM_ADAPT_UP_PCT", "50", 1); else unsetenv("DM_ADAPT_UP_PCT");
    game_mode_sync();   // presenting-frame policy initialization
    assert(dm_present_period_adapt(16666667) == 16666667);
    if (strcmp(mode, "rate") == 0) {
        const int rates[]={60,40,30};
        for(int i=0;i<3;i++){g_step=i;assert(dm_perf_rate_fps()==rates[i]);}
        graphics_target=60;assert(dm_perf_rate_fps()==60);
        graphics_target=40;assert(dm_perf_rate_fps()==40);
        graphics_target=30;assert(dm_perf_rate_fps()==30);
        graphics_target=-1;assert(dm_perf_rate_fps()==0);
        return 0;
    }
    if (strcmp(mode, "explicit") == 0) {
        // Exercise actual explicit graphics targets, not DM_ADAPTIVE_FPS=0.
        const int targets[]={60,40,30,-1};
        for(int i=0;i<4;i++){
            graphics_target=targets[i];dm_present_period_adapt(16666667);
            int step=g_step;
            g_nwork=g_nshown=64;g_ok_frames=121;g_last_change=0;
            for(int j=0;j<64;j++){g_work_hist[j]=step==2?10000000:40000000;g_late[j]=1;}
            // Neither overload nor a recovery opportunity may change explicit state.
            adapt_frame(step==2?10000000:40000000,20000000000ll);
            assert(g_step==step&&g_nwork==64&&g_nshown==64&&g_ok_frames==121);
        }
        graphics_target=0;dm_present_period_adapt(16666667);
        g_step=0;g_nwork=g_nshown=64;g_last_change=0;
        for(int j=0;j<64;j++){g_work_hist[j]=40000000;g_late[j]=1;}
        adapt_frame(40000000,20000000000ll);assert(g_step==0);
        adapt_frame(40000000,24000000000ll);assert(g_step==1);
        return 0;
    }
    if (strcmp(mode, "conflict") == 0) {
        g_nwork=g_nshown=64;
        for(int i=0;i<64;i++){g_work_hist[i]=40000000;g_late[i]=1;}
        adapt_frame(40000000,1000000000ll);
        assert(g_step==0&&g_last_change==1000000000ll);
        adapt_frame(40000000,4000000000ll);
        assert(g_step==0);
        adapt_frame(40000000,5000000000ll);
        assert(g_step==1);
        // Only count changes observed while the automatic step is active.
        interval_changes=100;
        adapt_frame(19000000,5100000000ll);
        interval_changes+=5;adapt_frame(19000000,5500000000ll);
        assert(g_step==1&&!g_rate_conflict.guest_controls);
        interval_changes++;adapt_frame(19000000,5600000000ll);
        assert(g_step==0&&g_rate_conflict.guest_controls);
        g_nwork=g_nshown=64;
        for(int i=0;i<64;i++){g_work_hist[i]=40000000;g_late[i]=1;}
        adapt_frame(40000000,15000000000ll);
        assert(g_step==0);
        graphics_target=30;
        assert(dm_present_period_adapt(16666667)==33333333);
        adapt_frame(40000000,16000000000ll);
        assert(g_step==2&&!g_rate_conflict.guest_controls);
        graphics_target=0;
        assert(dm_present_period_adapt(16666667)==16666667);
        assert(!g_last_change&&!g_nwork);
        dm_rate_conflict c={0};
        assert(!dm_rate_conflict_update(&c,1,0,40,1000000000ll));
        assert(!dm_rate_conflict_update(&c,1,0,45,2000000001ll)); // old window
        assert(!dm_rate_conflict_update(&c,1,0,1,2100000000ll)); // counter reset
        assert(!dm_rate_conflict_update(&c,2,0,7,2200000000ll)); // new step
        assert(!dm_rate_conflict_update(&c,2,2,99,2300000000ll)); // profile ceiling
        assert(!c.guest_controls);
        return 0;
    }
    if (strcmp(mode, "fixed60") == 0) {
        setenv("DM_ADAPTIVE_FPS", "0", 1);
        policy_refresh();
        g_step = 1; g_last_change = 0; g_nwork = 64; g_nshown = 64;
        for (int i = 0; i < 64; i++) { g_work_hist[i] = 28000000; g_late[i] = i < 12; }
        // Explicit fixed 60 overrides a previous 40 FPS adaptive state.
        assert(dm_present_period_adapt(16666667) == 16666667);
        assert(g_step == 0);
        for (int i = 0; i < 64; i++) adapt_frame(28000000, 6000000000ll + i * 16666667);
        assert(g_step == 0);   // no 40/30 downshift, even when work exceeds 16.7 ms
        return 0;
    }
    if (strcmp(mode, "pin") == 0) {
        // DM_FPS_PIN holds one step (the drawer's frame rate step sets it while the game runs):
        // work that would drop the rate leaves it where the pin puts it
        setenv("DM_FPS_PIN", "40", 1);
        policy_refresh();
        g_step = 1; g_last_change = 0; g_last_up = 0; g_nwork = 64; g_nshown = 64; g_ok_frames = 0;
        for (int i = 0; i < 64; i++) { g_work_hist[i] = 27000000; g_late[i] = i < 7; }
        adapt_frame(27000000, 6000000000ll);
        assert(g_step == 1);   // held at 40 fps, though the work says 30
        // a step the host does not know lets the rate adapt again (the variable is read every 30th frame)
        setenv("DM_FPS_PIN", "50", 1);
        policy_refresh();
        g_step = 1; g_last_change = 0; g_nwork = 64; g_nshown = 64;
        for (int i = 0; i < 64; i++) { g_work_hist[i] = 27000000; g_late[i] = i < 7; }
        adapt_frame(27000000, 6000000000ll);
        assert(g_step==1); // newly released pin must settle
        for (int i = 0; i < 31; i++) adapt_frame(27000000, 10000000000ll);
        assert(g_step == 2);   // 30 fps: the work decides again
        // 0 releases the pin, and 60 holds the short step against the same work
        setenv("DM_FPS_PIN", "0", 1);
        policy_refresh();
        g_step = 2; g_last_change = 0; g_nwork = 64; g_nshown = 64;
        for (int i = 0; i < 64; i++) { g_work_hist[i] = 27000000; g_late[i] = i < 7; }
        for (int i = 0; i < 31; i++) adapt_frame(27000000, 6000000000ll);
        assert(g_step == 2);   // 30 fps: the pin released, the work keeps it there
        setenv("DM_FPS_PIN", "60", 1);
        policy_refresh();
        g_step = 2; g_last_change = 0; g_nwork = 64; g_nshown = 64;
        for (int i = 0; i < 64; i++) { g_work_hist[i] = 27000000; g_late[i] = i < 7; }
        for (int i = 0; i < 31; i++) adapt_frame(27000000, 6000000000ll);
        assert(g_step == 0);   // 60 fps: the pin pulled it back up
        return 0;
    }
    g_step = 1; g_last_change = 1000000000ll; g_up_hold = 20000000000ll;
    g_nwork = 64; g_nshown = 64;
    for (int i = 0; i < 64; i++) g_work_hist[i] = mixed_work(i);
    assert(work_pct(50) == 15000000 && work_pct(90) == 27000000);
    adapt_frame(mixed_work(0), 2000000000ll);  // four-second settling hold
    assert(g_step == 1 && g_ok_frames == 0);
    for (int i = 1; i <= 121; i++) adapt_frame(mixed_work(i), 6000000000ll + i * 25000000ll);
    assert(g_step == 1);  // the longer recovery hold still applies
    assert(g_held_back == 121);
    assert(g_ok_frames == (median ? 121 : 0));
    adapt_frame(mixed_work(122), 21000000000ll);
    assert(g_step == (median ? 0 : 1));  // default p90 policy stays at 40

    g_step = 0; g_last_change = g_last_up = 21000000000ll;
    g_nwork = 64; g_nshown = 64;
    for (int i = 0; i < 64; i++) { g_work_hist[i] = 19000000; g_late[i] = i < 7; }
    adapt_frame(19000000, 24000000000ll);
    assert(g_step == 0);  // no early downshift within four seconds
    adapt_frame(19000000, 26000000000ll);
    assert(g_step == 1 && g_last_change == 26000000000ll);
    assert(g_up_hold == 40000000000ll);  // a failed recovery doubles the hold
    assert(g_nwork == 0 && g_nshown == 0 && g_ok_frames == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_adaptive_') as tmp:
            c = Path(tmp) / 'check.c'
            exe = Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for args in ([], ['median'], ['pin'], ['fixed60'], ['explicit'], ['conflict'], ['rate']):
                with self.subTest(policy=args or 'default'):
                    result = subprocess.run([str(exe), *args], capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
