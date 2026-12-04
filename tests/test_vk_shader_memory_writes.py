"""Exercise the replay shader memory-write classification."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ShaderMemoryWrites(unittest.TestCase):
    def test_guest_storage_writes_and_local_stores(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
        start = source.index("static int spv_wmem(")
        end = source.index("static int shader_wmem(", start)
        cases = r"""
#define INST(op, n) ((n << 16) | op)
#define HEADER 0x07230203, 0x00010300, 0, 32, 0
#define MODULE(name, ...) const uint32_t name[] = { HEADER, __VA_ARGS__ }
#define CHECK(m, expected) assert(spv_wmem(m, sizeof m / sizeof *m) == expected)
#define TYPES \
    INST(32, 4), 3, 12, 2, /* StorageBuffer pointer */ \
    INST(32, 4), 4, 7, 2   /* Function pointer */

int main(void) {
    MODULE(nested, TYPES, INST(59, 4), 3, 5, 12,
        INST(65, 5), 3, 6, 5, 10, INST(70, 6), 3, 7, 6, 10, 10,
        INST(62, 3), 7, 11);
    CHECK(nested, 1);
    MODULE(copy_sized, TYPES, INST(55, 3), 3, 5,
        INST(83, 4), 3, 6, 5, INST(64, 4), 6, 5, 10);
    CHECK(copy_sized, 1);
    MODULE(local, TYPES, INST(59, 4), 4, 5, 7,
        INST(66, 5), 4, 6, 5, 10, INST(62, 3), 6, 11);
    CHECK(local, 0);
    MODULE(read_only, TYPES, INST(59, 4), 3, 5, 12,
        INST(65, 5), 3, 6, 5, 10, INST(61, 4), 2, 8, 6,
        INST(227, 6), 2, 9, 6, 10, 11);
    CHECK(read_only, 0);
    MODULE(image, INST(99, 4), 5, 6, 7);
    CHECK(image, 1);
    MODULE(flag, INST(319, 4), 5, 10, 11);
    CHECK(flag, 1);
    MODULE(untyped, INST(17, 2), 4473);
    CHECK(untyped, 1);
    MODULE(truncated, INST(65, 5), 3);
    CHECK(truncated, 1);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            test = Path(temp) / "shader_memory_writes.c"
            exe = test.with_suffix("")
            test.write_text(
                "#include <assert.h>\n#include <stdint.h>\n#include <stdlib.h>\n"
                + source[start:end] + cases
            )
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=undefined", str(test), "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True, timeout=10)
