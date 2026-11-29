# Phase III consolidated device-test candidate

Branch: `fix/ffr-performance-audit-20261128`. The checkpoint containing this file supersedes checkpoint 45. Upstream recompiler/profile integration is retained; optional donor expansion is deferred.

## Gate before installing

- [ ] Exact candidate SHA, all host/SPIR-V and real-Vulkan validation jobs successful, including the 32 direct/staged RCAS and four crop/flip fallback comparisons.
- [ ] Exact push-triggered Android app workflow successful, including full Python discovery, native compile/link, signed APK, source stamp and pinned signing certificate verification. Do not confuse a successful PR workflow or a previously built artifact with the current signed build.
- [ ] Record Actions run ID, artifact ID/digest, builder APK SHA-256, signer and installed game runtime Git/ELF build ID. Keep an existing working APK/save backup. If the game was generated before the upstream recompiler merge, regenerate the guest once; a runtime-only upgrade does not apply recompiler changes to an old guest executable. Otherwise use the supported in-place runtime upgrade and verify the runtime stamp.

## Initial device acceptance (do not widen the candidate before collecting data)

Primary: FFR 1.0.1 on Galaxy S25 FE, Exynos 2400/Xclipse 940, 8 GB. Test the custom RADV Xclipse and Samsung driver separately; record driver and actual refresh. Secondary regression: Galaxy S20+/Adreno 650 on a known-good supported driver, with the same feature settings where supported. Do not equate source FPS with output FPS.

1. First establish a 30 FPS native/no-RCAS/no-LSFG baseline. Load the same save, play the same scene, rotate or switch surface and pause/resume once. Confirm graphical correctness, valid source tickets and no device/queue-idle failure.
2. Enable independent RCAS at 50%, then 100%, native/no-upscaler; verify Off and zero are equivalent bypasses, including when changing backend. Capture native RCAS direct/staged submission counts; inspect crop/flip/encoding fallback rather than assuming that no direct frames means the feature is broken. Repeat docked and handheld.
3. At fixed 60 FPS with frame generation disabled, reproduce the earlier sustained 60-to-40 FPS drift using an uninterrupted scene. Only after the degradation has been recorded, open/close the in-game menu once. Export the complete window around both states. If stable, collect a sustained baseline instead; do not manufacture a degradation. Compare source intervals, replay active/wall cost, queue residency, WSI acquisition, explicit pacing delay and real displayed outputs. Repeat 40 FPS and other refresh settings available on the device.
4. Enable LSFG fixed 2x and then Adaptive where compatible with refresh; verify fixed multiplier policy, no generated frames included in source-rate measurement, no duplicate sharpening, no prolonged recovery starvation. Exercise GSR1/FSR1/GSR2, internal scaling Off and previously problematic docked scene. Record requested/effective backend, source/target/actual dimensions, GSR2 fallback reasons, memory/thermal pressure and source cadence. Repeat the problem transition once for each driver.
5. Run a sustained normal gameplay session, including save/load, menus, surface recreation and settings transitions. Record any crash, LMK, GPU error, restart-required latch, stalls or memory growth. Stop the failing configuration and capture evidence rather than repeatedly reproducing a crash. Do not deliberately inject device loss on a physical phone.
6. Export the built-in render diagnostics at Performance level and a bounded Detailed capture of any failing transition. Preserve raw ZIPs, exact runtime/build identity, driver, settings, start/end state and observations. The analyzer's native_rcas report describes retained successful native-size RCAS submissions only; logical blit payload is not measured bandwidth or actual memory savings. Display feedback cannot prove GPU overload by itself.

## Acceptance and rollback

Physical acceptance is separate from build readiness. No historical SIGSEGV attribution, universal FPS stabilization or GPU speedup is established by isolated host tests. A failed retirement proof now preserves resources and suppresses further affected GPU work until restart, rather than freeing/reusing unknown in-flight allocations; this is not transparent device-loss recovery. If new regression occurs, keep the diagnostic archive and use the known-good prior artifact rather than replacing the retained branch history. Do not merge into android or tag a release until the device results and full CI are reviewed.
