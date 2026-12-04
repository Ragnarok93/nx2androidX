"""Exercise the production NativeActivity queue handoff with a fake Android looper."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


FRONT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/front_android.c'

NDK_STUBS = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>

typedef int ALooper;
typedef int AInputEvent;
typedef int ANativeActivity;
typedef int dm_java_event;
typedef struct {
    int attached, pending;
    AInputEvent event;
} AInputQueue;

static ALooper input_looper;
static AInputQueue first, second;
static int attachments, detachments, finishes, replacement;
static int (*callback)(int, int, void *);
static void *callback_queue;

static void AInputQueue_attachLooper(AInputQueue *q, ALooper *looper, int ident,
                                    int (*cb)(int, int, void *), void *data) {
    assert(looper == &input_looper && ident == 1);
    assert(data == q && !q->attached);
    q->attached = 1;
    ++attachments;
    callback = cb;
    callback_queue = data;
}

static void AInputQueue_detachLooper(AInputQueue *q) {
    assert(q->attached);
    q->attached = 0;
    ++detachments;
}

static int AInputQueue_getEvent(AInputQueue *q, AInputEvent **event) {
    assert(q->attached);
    if (!q->pending) return -1;
    q->pending = 0;
    *event = &q->event;
    return 0;
}

static void AInputQueue_finishEvent(AInputQueue *q, AInputEvent *event, int handled) {
    assert(q->attached && &q->event == event && handled);
    ++finishes;
}

static int java_event_from_input(AInputEvent *event, dm_java_event *snapshot) {
    *snapshot = *event;
    return 1;
}
static int handle_event(const dm_java_event *snapshot);
'''

CASES = r'''
static int handle_event(const dm_java_event *snapshot) {
    assert(*snapshot == 123);
    if (replacement) {
        replacement = 0;
        // Even the same address can represent a new queue lifetime.
        on_queue_destroyed(NULL, &second);
        on_queue_created(NULL, &second);
    }
    return 1;
}

int main(int argc, char **argv) {
    (void)argv;
    if (argc > 1) input_publish_looper(&input_looper);
    on_queue_created(NULL, &first);
    if (argc == 1) assert(!attachments && !first.attached);
    else assert(attachments == 1 && first.attached);
    on_queue_destroyed(NULL, &first);
    on_queue_created(NULL, &second);
    if (argc == 1) {
        assert(!attachments && !detachments);
        input_publish_looper(&input_looper);
    }
    assert(second.attached && !first.attached);
    assert(attachments == argc && detachments == argc - 1);
    on_queue_destroyed(NULL, &first); // stale teardown leaves the current queue alone
    assert(second.attached);

    second.event = 123;
    second.pending = 1;
    assert(callback(0, 0, callback_queue) == 1 && finishes == 1);
    second.pending = 1;
    replacement = 1;
    assert(callback(0, 0, callback_queue) == 1 && finishes == 1);
    assert(second.attached);
    second.pending = 1;
    assert(callback(0, 0, callback_queue) == 1 && finishes == 2);

    on_queue_destroyed(NULL, &second);
    assert(!second.attached && detachments == attachments);
    assert(callback(0, 0, callback_queue) == 1 && finishes == 2);
    return 0;
}
'''


class AndroidStandaloneInputQueue(unittest.TestCase):
    def test_native_queue_lifecycle_does_not_wait_for_looper_or_dispatch(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is required')
        front = FRONT.read_text()
        state = front[front.index('static pthread_mutex_t g_input_queue_mu'):front.index('static uint64_t g_btn;')]
        callback = front[front.index('static int on_input('):front.index('// ---- shaking the device')]
        publish = front[front.index('static void input_publish_looper('):front.index('static void *input_thread(')]
        lifecycle = front[front.index('static void on_queue_created('):front.index('// ---- the host ----')]
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 'input_queue.c'
            binary = Path(tmp) / 'input_queue'
            source.write_text(NDK_STUBS + state + callback + publish + lifecycle + CASES)
            subprocess.run(
                [cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread', str(source), '-o', str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True, timeout=5)
            subprocess.run([str(binary), 'looper-first'], check=True, timeout=5)
