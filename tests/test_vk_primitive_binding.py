"""Validate primitive buffer offsets and cut duplicate pool resolution."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PrimitiveBinding(unittest.TestCase):
    def test_binding_resolves_one_pool_for_buffer_and_range(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
        start = source.index("static VkBuffer primitive_buffer(")
        function = source[start:source.index("\n}", start) + 2]
        harness = r"""
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
typedef uintptr_t VkBuffer;
typedef uint64_t VkDeviceSize;
#define VK_NULL_HANDLE ((VkBuffer)0)
typedef struct { uint64_t lo, hi, end, boff; VkBuffer buf; } vkpool_t;
static vkpool_t backing = {16, 48, 96, 8, 1};
static unsigned lookups, warnings;
static vkpool_t *vk_pool_of(uint64_t addr, uint64_t len) {
    assert(len == 1);
    lookups++;
    return addr >= backing.lo && addr < backing.hi ? &backing : NULL;
}
static void vk_cross(int kind, uint64_t addr, uint64_t n, const vkpool_t *pool) {
    assert(kind == 2 || kind == 3);
    assert(pool == &backing && n > pool->hi - addr);
    warnings++;
}
"""
        cases = r"""
int main(void) {
    VkDeviceSize offset = 0;
    assert(primitive_buffer(20, 28, &offset, 2) == 1 && offset == 12);
    assert(lookups == 1 && warnings == 0);
    assert(primitive_buffer(20, 29, &offset, 2) == 1 && offset == 12);
    assert(lookups == 2 && warnings == 1);
    assert(primitive_buffer(47, UINT64_MAX, &offset, 3) == 1 && offset == 39);
    assert(lookups == 3 && warnings == 2);
    assert(primitive_buffer(47, 0, &offset, 3) == 1 && offset == 39);
    assert(lookups == 4 && warnings == 2);
    assert(!primitive_buffer(48, 8, &offset, 3) && offset == 39);
    assert(lookups == 5 && warnings == 2);
    backing.end = backing.hi;
    assert(primitive_buffer(47, 2, &offset, 3) == 1);
    assert(lookups == 6 && warnings == 2);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            test = Path(temp) / "primitive_binding.c"
            exe = test.with_suffix("")
            test.write_text(harness + function + cases)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=undefined", str(test), "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True, timeout=10)
