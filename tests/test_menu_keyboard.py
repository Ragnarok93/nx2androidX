"""Run the standalone Android host's key dispatch without an Android device."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class MenuKeyboard(unittest.TestCase):
    def test_native_key_dispatch(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed')
        src = (DM / 'android/front_android.c').read_text(encoding='utf-8')
        header = (DM / 'android/jni_android.h').read_text(encoding='utf-8')
        event = header[header.index('typedef struct {'):header.index('} dm_java_event;') + len('} dm_java_event;')]
        mapping = src[src.index('static uint64_t key_bit('):src.index('static int32_t axis(')]
        start = src.index('static int menu_keyboard(')
        # Stop after the key branch, before the motion/joystick handlers.
        end = src.index('\n    }\n', src.index('if (type == AINPUT_EVENT_TYPE_KEY)', start))
        dispatch = src[start:end] + '\n    }\n    return 0;\n}\n'
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / 'keyboard.c'
            source.write_text('\n'.join((STUBS, event, CALLBACKS, mapping, dispatch, CHECKS)), encoding='utf-8')
            exe = source.with_suffix('')
            subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(DM / 'host'),
                            str(source), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], cwd=d, check=True)


STUBS = r'''
#include <assert.h>
#include <stdatomic.h>
#include "dm_input.h"
#define LOG(...) ((void)0)
enum {
    AINPUT_EVENT_TYPE_KEY = 1, AINPUT_SOURCE_KEYBOARD = 0x101,
    AINPUT_SOURCE_GAMEPAD = 0x401,
    AKEY_EVENT_ACTION_DOWN = 0, AKEY_EVENT_ACTION_UP = 1,
    AKEYCODE_BACK = 4, AKEYCODE_DPAD_UP = 19, AKEYCODE_DPAD_DOWN,
    AKEYCODE_DPAD_LEFT, AKEYCODE_DPAD_RIGHT, AKEYCODE_DPAD_CENTER,
    AKEYCODE_M = 41, AKEYCODE_N = 42, AKEYCODE_TAB = 61, AKEYCODE_ENTER = 66, AKEYCODE_MENU = 82,
    AKEYCODE_BUTTON_A = 96, AKEYCODE_BUTTON_B, AKEYCODE_BUTTON_X = 99, AKEYCODE_BUTTON_Y,
    AKEYCODE_BUTTON_L1 = 102, AKEYCODE_BUTTON_R1, AKEYCODE_BUTTON_L2, AKEYCODE_BUTTON_R2,
    AKEYCODE_BUTTON_THUMBL, AKEYCODE_BUTTON_THUMBR, AKEYCODE_BUTTON_START,
    AKEYCODE_BUTTON_SELECT, AKEYCODE_BUTTON_MODE, AKEYCODE_ESCAPE, AKEYCODE_NUMPAD_ENTER = 160,
    AMETA_SHIFT_ON = 1, AMETA_ALT_ON = 2, AMETA_ALT_LEFT_ON = 16, AMETA_ALT_RIGHT_ON = 32,
    AMETA_SHIFT_LEFT_ON = 64, AMETA_SHIFT_RIGHT_ON = 128,
    AMETA_CTRL_ON = 0x1000, AMETA_CTRL_LEFT_ON = 0x2000, AMETA_CTRL_RIGHT_ON = 0x4000,
    AMETA_META_ON = 0x10000, AMETA_META_LEFT_ON = 0x20000, AMETA_META_RIGHT_ON = 0x40000
};
'''

CALLBACKS = r'''
static _Atomic int g_menu, g_tx_on, g_overlay = 1, g_pad_in = -1;
static int g_pad_used, opens, closes, highlight, actions, text_keys, haptics, published;
static uint64_t g_btn, last_action;
static int tx_key(const dm_java_event *e) { (void)e; text_keys++; return 1; }
static void menu_open(int hi) { opens++; highlight = hi; g_menu = 1; }
static void menu_close(void) { closes++; g_menu = 0; }
static void menu_key(uint64_t bit) { actions++; last_action = bit; }
static void dm_haptics_android_device_player(int player, int device) {
    assert(player == 0 && device == 7);
    haptics++;
}
void dm_pad_players(uint32_t mask) { assert(mask == 1); }
static void pad_publish(void) { published++; }
'''

CHECKS = r'''
static int send(int source, int key, int meta, int action, int repeat) {
    dm_java_event e = {.type = AINPUT_EVENT_TYPE_KEY, .source = source, .device = 7,
                       .key_code = key, .key_meta = meta, .key_action = action, .key_repeat = repeat};
    return handle_event(&e);
}

static void press(int key, int meta) {
    assert(send(AINPUT_SOURCE_KEYBOARD, key, meta, AKEY_EVENT_ACTION_DOWN, 0));
    assert(send(AINPUT_SOURCE_KEYBOARD, key, meta, AKEY_EVENT_ACTION_DOWN, 1));
    assert(send(AINPUT_SOURCE_KEYBOARD, key, meta, AKEY_EVENT_ACTION_UP, 0));
}

int main(void) {
    const int keyboard = AINPUT_SOURCE_KEYBOARD, pad = AINPUT_SOURCE_GAMEPAD;
    const int down = AKEY_EVENT_ACTION_DOWN, up = AKEY_EVENT_ACTION_UP;
    const int m = AKEYCODE_M, ctrl = AMETA_CTRL_ON;
    assert(!send(keyboard, m, 0, down, 0));
    assert(!send(keyboard, AKEYCODE_N, ctrl, down, 0));
    assert(!send(keyboard, AKEYCODE_ENTER, 0, down, 0));
    assert(!send(keyboard, AKEYCODE_TAB, 0, down, 0));
    assert(!send(keyboard, AKEYCODE_ESCAPE, 0, down, 0));
    const int other[] = {AMETA_SHIFT_ON, AMETA_SHIFT_LEFT_ON, AMETA_SHIFT_RIGHT_ON,
                         AMETA_ALT_ON, AMETA_ALT_LEFT_ON, AMETA_ALT_RIGHT_ON,
                         AMETA_META_ON, AMETA_META_LEFT_ON, AMETA_META_RIGHT_ON};
    for (unsigned i = 0; i < sizeof other / sizeof *other; ++i)
        assert(!send(keyboard, m, ctrl | other[i], down, 0));
    g_tx_on = 1;
    press(m, ctrl);
    assert(text_keys == 3 && !opens && !closes);
    g_tx_on = 0;

    // A held shortcut toggles only once, even if the key is repeated or released.
    press(m, AMETA_CTRL_LEFT_ON);
    assert(g_menu && opens == 1 && closes == 0 && highlight == 0);
    press(m, AMETA_CTRL_RIGHT_ON);
    assert(!g_menu && opens == 1 && closes == 1);
    press(m, ctrl);
    assert(g_menu && opens == 2 && closes == 1 && !actions);
    const struct { int key, meta; uint64_t bit; } keys[] = {
        {AKEYCODE_DPAD_LEFT, 0, DM_BTN_LEFT}, {AKEYCODE_DPAD_RIGHT, 0, DM_BTN_RIGHT},
        {AKEYCODE_DPAD_UP, 0, DM_BTN_UP}, {AKEYCODE_DPAD_DOWN, 0, DM_BTN_DOWN},
        {AKEYCODE_TAB, 0, DM_BTN_R}, {AKEYCODE_TAB, AMETA_SHIFT_ON, DM_BTN_L},
        {AKEYCODE_TAB, AMETA_SHIFT_LEFT_ON, DM_BTN_L}, {AKEYCODE_TAB, AMETA_SHIFT_RIGHT_ON, DM_BTN_L},
        {AKEYCODE_ENTER, 0, DM_BTN_A}, {AKEYCODE_NUMPAD_ENTER, 0, DM_BTN_A},
        {AKEYCODE_DPAD_CENTER, 0, DM_BTN_A}, {AKEYCODE_ESCAPE, 0, DM_BTN_B}
    };
    for (unsigned i = 0; i < sizeof keys / sizeof *keys; ++i) {
        press(keys[i].key, keys[i].meta);
        assert(actions == (int)i + 1 && last_action == keys[i].bit);
    }
    assert(g_overlay && !g_pad_used && g_pad_in == -1 && !haptics && !published && !g_btn);

    // Mixed-source controllers must still take the controller path for D-pad keys.
    int before = actions;
    assert(send(keyboard | pad, AKEYCODE_DPAD_DOWN, 0, down, 0));
    assert(g_pad_used && g_pad_in == 7 && haptics && last_action == DM_BTN_DOWN);
    assert(send(keyboard | pad, AKEYCODE_DPAD_DOWN, 0, up, 0) && actions == before + 1);
    // Existing menu keys and the controller's swapped face buttons still work.
    assert(send(pad, AKEYCODE_BUTTON_A, 0, down, 0) && last_action == DM_BTN_B);
    assert(send(pad, AKEYCODE_BUTTON_B, 0, down, 0) && last_action == DM_BTN_A);
    assert(!published && !g_btn);
    assert(send(pad, AKEYCODE_BUTTON_MODE, 0, down, 0) && !g_menu);
    assert(send(pad, AKEYCODE_BACK, 0, down, 0) && g_menu && highlight == -1);
    assert(send(pad, AKEYCODE_MENU, 0, down, 0) && !g_menu);
    assert(send(pad, AKEYCODE_BUTTON_A, 0, down, 0) && g_btn == DM_BTN_B);
    assert(send(pad, AKEYCODE_BUTTON_A, 0, up, 0) && !g_btn);
    assert(!g_overlay && g_pad_used && g_pad_in == 7 && haptics && published == 2);
    return 0;
}
'''


if __name__ == '__main__':
    unittest.main()
