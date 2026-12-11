"""Exercise the restart-only flag storage and startup application."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import host_cc


ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(host_cc.posix(), "POSIX C compiler required")
class RadvTestFlags(unittest.TestCase):
    def test_round_trip_and_driver_gate(self):
        source = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "nxnative/dm/android/radv_test_flags.h"
#include "nxnative/dm/android/gfx_vk_bc_pressure.h"

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *root = argv[1];
    unsigned compatibility = (1u << RADV_TEST_DCC) | (1u << RADV_TEST_BC4_BC3);
    assert(radv_test_profile("1", "SM-S731U", "vulkan.radeon.so") == compatibility);
    assert(!radv_test_profile("1", "SM-S731U", "vulkan.freedreno.so"));
    assert(!radv_test_profile("1", "SM-G986U1", "vulkan.radeon.so"));
    assert(!radv_test_profile("0", "SM-S731U", "vulkan.radeon.so"));
    assert(!radv_test_profile(NULL, "SM-S731U", "vulkan.radeon.so"));
    assert(!radv_test_profile("invalid", "SM-S731U", "vulkan.radeon.so"));
    assert(radv_test_load_default(root, compatibility) == compatibility);
    setenv("RADV_XCLIPSE_DCC", "1", 1);
    assert(radv_test_profile("1", "SM-S731U", "vulkan.radeon.so") == (1u << RADV_TEST_BC4_BC3));
    unsetenv("RADV_XCLIPSE_DCC");
    assert(radv_test_save(root, 0) && !radv_test_load_default(root, compatibility));
    assert(radv_test_save(root, compatibility));
    setenv("DM_VK_DRIVER", "vulkan.radeon.so", 1);
    assert(radv_test_apply(root) == compatibility);
    assert(!strcmp(getenv("RADV_XCLIPSE_BC4_BC3"), "1"));
    assert(!strcmp(getenv("RADV_XCLIPSE_DCC"), "0"));
    assert(!radv_test_cpu_mask() && !getenv("RADV_XCLIPSE_NO_BC_EMU"));
    assert(radv_test_save(root, 0));
    unsigned mask = (1u << RADV_TEST_DLC) | (1u << RADV_TEST_BC);
    assert(!radv_test_load(root) && radv_test_save(root, mask));
    assert(radv_test_load(root) == mask && !radv_test_save(root, 1u << RADV_TEST_COUNT));
    setenv("DM_VK_DRIVER", "libvulkan.freedreno.so", 1);
    assert(!radv_test_apply(root) && !getenv("RADV_XCLIPSE_DLC"));
    setenv("RADV_XCLIPSE_DCC", "0", 1);
    setenv("DM_VK_DRIVER", "libvulkan.radeon.so", 1);
    assert(radv_test_apply(root) == mask);
    assert(!strcmp(getenv("RADV_XCLIPSE_DLC"), "1"));
    assert(!strcmp(getenv("RADV_XCLIPSE_NO_BC_EMU"), "1"));
    assert(!strcmp(getenv("RADV_XCLIPSE_DCC"), "0"));
    assert(!getenv("RADV_DEBUG"));
    mask |= 1u << RADV_TEST_HIZ;
    assert(radv_test_save(root, mask));
    assert(radv_test_apply(root) == mask && !strcmp(getenv("RADV_DEBUG"), "nohiz"));
    assert(!setenv("RADV_DEBUG", "nodcc,~nohiz", 1));
    assert(radv_test_apply(root) == mask && radv_test_apply(root) == mask);
    assert(!strcmp(getenv("RADV_DEBUG"), "nodcc,~nohiz,nohiz"));
    // Legacy four-bit masks still round-trip. Selective flags do not force
    // global no-BC mode and do not leak to other Vulkan drivers.
    mask = (1u << RADV_TEST_BC7_SRGB) | (1u << RADV_TEST_BC_SNORM) |
           (1u << RADV_TEST_BC5_ALIAS) | (1u << RADV_TEST_BC1_CPU) |
           (1u << RADV_TEST_BC7_CPU);
    unsetenv("RADV_XCLIPSE_NO_BC_EMU");
    assert(radv_test_save(root, mask) && radv_test_load(root) == mask);
    setenv("DM_VK_DRIVER", "libvulkan.freedreno.so", 1);
    assert(!radv_test_apply(root) && !radv_test_cpu_mask());
    setenv("DM_VK_DRIVER", "libvulkan.radeon.so", 1);
    assert(radv_test_apply(root) == mask);
    assert(!getenv("RADV_XCLIPSE_NO_BC_EMU"));
    assert(!strcmp(getenv("RADV_XCLIPSE_BC7SRGB_RGBA8"), "1"));
    assert(!strcmp(getenv("RADV_XCLIPSE_BCSNORM_EXACT"), "1"));
    assert(!strcmp(getenv("RADV_XCLIPSE_BC5_ALIAS"), "0"));
    assert(radv_test_cpu_mask() == 65u);
    const unsigned expected[] = {1,1,2,4,1,1,2,4,8,8,16,16,64,64,32,32};
    for (int f = 0x41; f <= 0x50; ++f) {
        unsigned bit = expected[f - 0x41];
        assert(radv_bc_family_bit(f) == bit);
        assert(radv_bc_decode_required(f, 1, 65) == !!(bit & 65));
        assert(!radv_bc_decode_required(f, 1, 0));
        assert(radv_bc_decode_required(f, 0, 0));
    }
    assert(!radv_bc_decode_required(0x25, 0, 127));
    assert(!radv_bc_decode_required(0x79, 0, 127));
    const uint64_t mib = 1ull << 20;
    assert(nx_bc_pressure_low(761 * 1024, 1, 4000000001ull));
    assert(!nx_bc_pressure_low(1024 * 1024, 1, 2));
    assert(!nx_bc_pressure_low(761 * 1024, 1, 5000000002ull));
    assert(nx_bc_pressure_low(0, 1, 2)); // valid zero KiB is critical
    assert(!nx_bc_pressure_low(0, 0, 2)); // no observation
    assert(!nx_bc_pressure_low(761 * 1024, 5, 2));
    assert(nx_bc_scratch_trim(32*mib, 0, 0, 8*mib, 0));
    assert(!nx_bc_scratch_trim(32*mib, 1, 0, 8*mib, 0));
    assert(nx_bc_scratch_trim(32*mib, 1, 0, 8*mib, 1));
    assert(!nx_bc_scratch_trim(8*mib, 1, 8*mib, 8*mib, 1));
    assert(nx_bc_scratch_trim(8*mib, 1, 16*mib, 8*mib, 1));
    assert(nx_bc_image_block_empty(64, 64));
    assert(!nx_bc_image_block_empty(64, 63));
    assert(!nx_bc_image_block_empty(0, 0));
    assert(radv_test_save(root, 0) && !radv_test_load(root));
    char path[620];
    assert(radv_test_path(path, sizeof path, root));
    FILE *corrupt = fopen(path, "w");
    assert(corrupt);
    fputs("1 extra data", corrupt);
    fclose(corrupt);
    assert(!radv_test_load(root));
    assert(!radv_test_load_default(root, compatibility)); // corrupt saved state does not silently enable flags
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "flags.c").write_text(source, encoding="utf-8")
            exe = path / "flags"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT), str(path / "flags.c"), "-o", str(exe)], check=True)
            env = {key: value for key, value in os.environ.items() if not key.startswith("RADV_XCLIPSE_") and key != "RADV_DEBUG" and not key.startswith("DM_VK_X_BC")}
            subprocess.run([str(exe), tmp], check=True, env=env)
