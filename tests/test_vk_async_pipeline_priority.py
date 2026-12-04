"""Check that a required graphics pipeline bypasses the speculative backlog."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AsyncPipelinePriority(unittest.TestCase):
    def test_priority_is_exact_and_preserves_queue_membership(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
        start = source.index("static void async_pipe_prioritize(")
        end = source.index("static VkPipeline graphics_lookup_locked(", start)
        function = source[start:end]
        lookup = source[end:source.index("\n}", end)]
        self.assertIn("p == PIPE_PENDING && waiting", lookup)
        self.assertLess(
            lookup.index("async_pipe_prioritize(k)"), lookup.index("vk_pipe_wait_locked(")
        )
        eligibility = source.split("static int async_pipe_allowed(", 1)[1].split("\n}", 1)[0]
        self.assertIn("if (shader_wmem(S.sh[stage])) return 0;", eligibility)
        harness = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
typedef struct { uint64_t shader[3]; uint32_t variant; } pkey;
enum { APQ = 8 };
static pkey g_apq[APQ];
static int g_apq_t, g_apq_h;
static pthread_mutex_t g_apq_mu = PTHREAD_MUTEX_INITIALIZER;
"""
        cases = r"""
int main(void) {
    static const pkey first = {{1, 2, 3}, 1}, second = {{1, 2, 3}, 2};
    static const pkey required = {{1, 2, 3}, 3}, absent = {{1, 2, 3}, 4};
    g_apq_t = 7; g_apq_h = 10;
    g_apq[7] = first; g_apq[0] = second; g_apq[1] = required;
    async_pipe_prioritize(&required);
    assert(g_apq_t == 7 && g_apq_h == 10);
    assert(g_apq[7].variant == 3 && g_apq[0].variant == 2 && g_apq[1].variant == 1);
    async_pipe_prioritize(&required);
    async_pipe_prioritize(&absent);
    assert(g_apq[7].variant == 3 && g_apq[0].variant == 2 && g_apq[1].variant == 1);
    ++g_apq_t;  /* the worker already owns the key */
    async_pipe_prioritize(&required);
    assert(g_apq_t == 8 && g_apq_h == 10);
    assert(g_apq[0].variant == 2 && g_apq[1].variant == 1);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            test = Path(temp) / "async_priority.c"
            exe = test.with_suffix("")
            test.write_text(harness + function + cases)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
                 "-fsanitize=undefined", str(test), "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True, timeout=10)
