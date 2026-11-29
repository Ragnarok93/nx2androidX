"""Host-side test of the actual Android launch-context boundary."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'nxnative/dm/android'

@unittest.skipUnless(shutil.which('cc'), 'C compiler required')
class CollectionLaunch(unittest.TestCase):
    def test_startup_only_one_shot_context(self):
        source = r'''
#include "collection_launch.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#define APP UINT64_C(0x010099801C4FA000)
#define PID (APP + 1)
static const unsigned char param[] = {0, 1, 0xff, 0, 42};
static atomic_int winners;
static void *pop(void *unused) {
    (void)unused;
    unsigned char data[sizeof param]; size_t len = 99;
    if (dm_collection_pop(&len, data, sizeof data)) {
        assert(len == sizeof param && !memcmp(data, param, len));
        atomic_fetch_add(&winners, 1);
    } else assert(len == 0);
    return NULL;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    size_t len = 99; unsigned char out[sizeof param] = {0};
    assert(dm_collection_previous() == -1);
    assert(!dm_collection_pop(&len, out, sizeof out) && len == 0);
    if (!strcmp(argv[1], "default")) {
        dm_collection_freeze();
        assert(!dm_collection_prepare(APP, PID, PID, 0, param, sizeof param));
        assert(dm_collection_previous() == -1);
        return 0;
    }
    assert(!dm_collection_prepare(APP, PID, APP, 0, param, sizeof param));
    assert(!dm_collection_prepare(APP + 1, PID, PID, 0, param, sizeof param));
    assert(!dm_collection_prepare(APP, APP + 256, APP + 256, 0, param, sizeof param));
    assert(!dm_collection_prepare(APP, PID, PID, 256, param, sizeof param));
    assert(!dm_collection_prepare(APP, PID, PID, -2, param, sizeof param));
    assert(!dm_collection_prepare(APP, PID, PID, -1, param, sizeof param));
    assert(!dm_collection_prepare(APP, PID, PID, 0, NULL, 1));
    assert(!dm_collection_prepare(APP, PID, PID, 0, param, DM_COLLECTION_PARAM_MAX + 1));
    if (!strcmp(argv[1], "empty")) {
        assert(dm_collection_prepare(APP, PID, PID, 0, NULL, 0));
        dm_collection_freeze();
        assert(dm_collection_previous() == 0);
        assert(!dm_collection_pop(&len, out, sizeof out) && len == 0);
        return 0;
    }
    unsigned char input[sizeof param]; memcpy(input, param, sizeof input);
    assert(dm_collection_prepare(APP, PID, PID, 0, input, sizeof input));
    memset(input, 0, sizeof input);
    assert(!dm_collection_prepare(APP, PID, PID, 1, param, sizeof param));
    assert(!dm_collection_pop(&len, out, sizeof out) && len == 0);
    assert(dm_collection_previous() == -1);
    dm_collection_freeze();
    assert(dm_collection_previous() == 0);
    assert(!dm_collection_prepare(APP, PID, PID, 1, param, sizeof param));
    assert(!dm_collection_pop(&len, out, sizeof out - 1) && len == 0);
    assert(!dm_collection_pop(&len, NULL, sizeof out) && len == 0);
    pthread_t threads[16];
    for (int i = 0; i < 16; i++) assert(!pthread_create(&threads[i], NULL, pop, NULL));
    for (int i = 0; i < 16; i++) assert(!pthread_join(threads[i], NULL));
    assert(atomic_load(&winners) == 1);
    assert(!dm_collection_pop(&len, out, sizeof out) && len == 0);
    assert(dm_collection_previous() == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            (p / 'test.c').write_text(source)
            exe = p / 'test'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-I', str(SRC), str(p / 'test.c'), str(SRC / 'collection_launch.c'),
                            '-o', str(exe)], check=True)
            for mode in ('default', 'empty', 'handoff'):
                with self.subTest(mode=mode):
                    subprocess.run([str(exe), mode], check=True)

if __name__ == '__main__':
    unittest.main()
