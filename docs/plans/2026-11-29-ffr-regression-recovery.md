# FFR regression recovery — checkpoint

Base integration SHA: 2f95dd64c3acc669e203267d073a2da938b2222c.
Regressed capture runtime: 66b5426c6ba3665d96b367d1d7b05456be932cea.
Candidate branch: test/ffr-pipeline-cache-recovery-20261129.

## Evidence and status

- HOST VERIFIED: persistent cache filename collision. The supplied capture contains Samsung cache publication (221108 bytes), Samsung reload, then RADV cache rejection and publication (305904 bytes). Old cache implementation failed the alternating-driver path assertion (exit 134); identical production cache source from this branch passed four isolated C cases (alternating drivers, legacy migration, corrupt cache rejection, pack-replacement migration) compiled with -Wall -Wextra -Werror and UBSan using controlled Vulkan and OpenSSL SHA-256 adapters. Source Git blob 853ec5d323a77829c446c81c0ff29b3e5c448b4a; original b6ffe981ef3dd19b2597f7189b65f435a4453cd1.
- HOST VERIFIED: identity filename helper and fail-closed source performance comparator. Three local Python tests passed; actual supplied mixed capture rejected (FG enabled). This is not gameplay performance testing.
- OPEN: full repository CI, Android signed artifact and device acceptance.
- OPEN: shader FP lowering regression hypothesis. Compare cache-only runtime upgrade first, then shader rollback recompilation. Disabling correctness passes is experimental; reject if graphical/numerical accuracy regresses.
- OPEN: upstream guest rewriter regression isolation; exact immediate prior faster build and matching raw capture unavailable.
- OPEN: sustained source cadence, memory-pool finalization, descriptor overhead, prewarm admission, GSR2/LSFG starvation. Do not remove pressure/lifetime guards based on aggregate metrics. Pressure thresholds and texel-view retirement scan predate captured regression.
- OPEN: monitor total disk usage of per-driver cache products across driver updates; old cache is intentionally not deleted.

## Hard performance acceptance

Use identical S25 FE, RADV version, save and route, thermal state, fixed source FPS, display refresh, docked/handheld mode, native reconstruction, no RCAS and no LSFG. Preserve raw captures and complete APK/guest/shader identities. Warm each cache equivalently before sustained tests; separately measure cold compilation and cache switching. Export at least 601 contiguous source frames per run, same interval count; repeat both modes and use longer retained windows when possible. Do not discard long intervals. Run:
```
python devtools/ffr_perf_gate.py prior.zip candidate.zip
```
Exit 0 requires candidate source FPS >= baseline and p95/p99/max frame times <= baseline; exit 1 means regression; exit 2 means invalid evidence. This base-only tool rejects mixed configuration, missing tickets, differing drivers, rejected real frames and enabled FG; it cannot verify scene, thermal state, visual accuracy or actual guest/shader equivalence. Independently verify those and no crashes/LMK. Then exercise reconstruction and FG at matching quality and source FPS, Samsung and Adreno regressions separately. Historical 47.94 FPS aggregate is context only, not a matched device acceptance result.

Do not merge into android or tag a release until signed build, all host/Vulkan tests and physical performance/correctness pass. No device or prior matching raw capture was available to this session.
