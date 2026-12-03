# Standalone Android BC4 release-driver probe

This is a diagnostic executable, not a game runtime change. It uses the
same adrenotools_open_libvulkan custom-driver ABI and flags as gfx_vk_core.c,
then obtains every Vulkan entry point through the selected loader's
vkGetInstanceProcAddr/vkGetDeviceProcAddr. No link-time libvulkan and no
silent system fallback after a custom-driver request.

The Android APK workflow publishes nx2a-android-bc4-driver-probe separately
from the APK. It contains an arm64 Android API 26 executable, source commit, ELF build ID
and SHA256SUMS. On a Linux workstation with the NDK and spirv-tools:

```sh
ndk="$ANDROID_HOME/ndk/27.3.13750724"
CC="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android26-clang" \
 python3 tests/run_vk_bc4_pixels.py --glslc "$ndk/shader-tools/linux-x86_64/glslc" --output out/bc4-pixels
```

Use the official JimVulkan Android release archive (not glibc or Wayland).
As of this checkpoint v1.9.0, cc87fdf, SHA256
204e0201bc70b0476fa134ab642071e79d1a943b07af0434478179406de28a8f.
Re-resolve releases/latest before device testing. Verify the archive checksum,
extract all needed libraries, retain original filenames. Obtain the five
matching adrenotools libraries built by packaging/android-apk/build_adrenotools.py
or a verified compatible game APK. Do not assume access to app-private files.
Stage these in an executable, shell-readable directory on the device, e.g.
a dedicated /data/local/tmp subdirectory; this is a proposed no-root shell
test, not an already validated Android linker namespace.

```sh
adb shell mkdir -p /data/local/tmp/nx2a-bc4/hooks /data/local/tmp/nx2a-bc4/driver
adb push out/bc4-pixels /data/local/tmp/nx2a-bc4/
adb shell chmod 755 /data/local/tmp/nx2a-bc4/bc4-pixels
adb shell '/data/local/tmp/nx2a-bc4/bc4-pixels --system'
adb shell '/data/local/tmp/nx2a-bc4/bc4-pixels --custom /data/local/tmp/nx2a-bc4/hooks /data/local/tmp/nx2a-bc4/driver/vulkan.radeon.so 3'
```

Create the directories first and stage the actual libraries; the command
paths are examples. Driver ID 3 is VK_DRIVER_ID_MESA_RADV. The probe logs
actual driver ID/name/info/version/API/UUID and fails with code 2 on a loader
or identity error, code 1 on pixel mismatch or a failed Vulkan CHECK, code 0 on
success. Failed assertions or signals are also failures. Verify the revision in the reported info against the archive;
ID alone does not identify a release. To compare the existing game profile,
repeat with `RADV_XCLIPSE_BC4_BC3=1 RADV_XCLIPSE_DCC=0`
for the current BOTW profile. For the official-default run leave the matching
environment variables and Android debug properties unset. Hash the staged
driver library and verify it against the archive's vulkan.radeon.so. Record
the relevant debug properties before the run. Keep each configuration in
its own process and retain the exit code and full output. Do not assume these
are official defaults. Record the full command, driver archive SHA, env
and output. A shell namespace or SELinux failure is not a rendering failure;
an app-process probe may still be needed. Do not alter SELinux or use root.

Ten cases cover 262x40 BC4, six individual mips of 32x32x32, a six-layer
array, and 16x8 BC4/BC5 SNORM. Each volume case initializes all six mips in the same image, edits
one selected slice range in one mip and checks the raw contents of every mip.
Pixel checks exercise both UNORM endpoint orders and interpolated indices. The
262x40 case changes the partially covered edge block using an integer color
attachment clear and samples through a logical red-to-green swizzle. Volume, array and signed cases use transfer patches. Signed pixel checks compare
texel fetches and linear midpoints across neighboring columns, including block
boundaries and clamp-to-edge. The fetch tolerance is one code value. Linear midpoint tolerance adds half a
code value for final rounding. The probe separately checks the immediate
post-upload image and the post-writeback result. Raw bytes are always compared
with the logical input. In v1.9.0, radv_image.c can alias compatible BC4/BC5
EAC storage and radv_meta_copy.c can transcode directly into that storage. A
raw mismatch already at upload can therefore indicate driver carrier aliasing.
Use a separate `RADV_XCLIPSE_BC5_ALIAS=0` control to test the interpretation.
The BOTW BC3 override routes BC4 UNORM around that same-size EAC alias. Its
signed cases can still use EAC unless separately controlled. Use
`RADV_XCLIPSE_BCSNORM_EXACT=1` only for a separate signed-format control.

The host custom-loader shim exercises dispatch and identity rejection. On-device
execution is needed to validate Android adrenotools and the selected driver.
Actual guest shader draws, repeated use, aliasing, CPU refresh and depth/stencil
remain separate probes.
