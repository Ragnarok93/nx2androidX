# FFR regression recovery — checkpoint

Base integration SHA: 2f95dd64c3acc669e203267d073a2da938b2222c.
Regressed capture runtime: 66b5426c6ba3665d96b367d1d7b05456be932cea.
Candidate branch: test/ffr-fp-lowering-rollback-20261129.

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

## Consolidated rollback checkpoint — nested lookup and shader expansion

All further work is on this original rollback branch; do not split new branches. The integration base remains 2f95dd64. The previously created cache-only branch is not the working branch; its fixes are already present here.

- Identified introduction: 4f817fbbaf8ca50bbd710d3b4d276fc98359ab58 changed the locked lookup to scan all live pools if a containing candidate has the sticky has_inner flag. Prior d31e6d92 used binary search for a containing last-start pool, but did not always select the smallest containing nested resource. Do not revert the correctness rule.
- RED: production-function C fixture with 4,096 synthetic pools, a sticky overlap flag, and 100 repeated identical ranges: 409600 full-table entries visited; assertion visits==0 failed (exit 134). GREEN after a01d1eb3b0f62e3a548e0c9248b68dfb38bd5ccc: 0 repeat visits, cross-chunk miss reuse, generation invalidation and replacement ownership assertions passed (exit 0, UBSan, -Wall -Wextra -Werror). Existing nested selection fixture passed separately (exit 0). The tests use extracted production function bodies and a controlled pool table, not the entire Android runtime. Remote tests/test_vk_pool_nested_lookup.py updated for generation contract, including indirect-compute fixture dependency audit (it already defines g_pool_gen).
- Uninstrumented host microbenchmark, -O2, 100,000 lookups over 16 repeated ranges, 4096 synthetic live pools, three runs: historical indexed lookup 1.679/2.123/1.627 ms; regressed lookup 245.196/260.615/233.731 ms; corrected lookup 1.883/1.880/1.835 ms. Synthetic workload deliberately stresses sticky overlaps; actual FFR pool count and lookup distribution are not present in the diagnostic capture. The corrected median is close to but still ~12% slower than the historical unsafe lookup in this fixture. No claim of actual game speedup or baseline parity.
- Exact SPIR-V helpers copied to host and verified via git hash-object against repository blob IDs (spv_builder 47b77025, spv_module 7d78b036, spv_half 217aee9a, spv_precise b6bb9a08). Executed the repository's synthetic half-pack and precise min/max/clamp fixture shapes: half-pack module 308 -> 2176 bytes, 19 -> 118 SPIR-V instructions; helper contains 72 executable instructions per call before driver optimization. Precise module 312 -> 456 bytes, 18 -> 26 instructions, three IsNan and three Select additions. Idempotence and structural assertions passed. This proves IR expansion, not dynamic GPU instruction count, shader coverage, performance, or rollback correctness on Xclipse. Original FFR shader bytecode and matched prior DMSV are not available.
- Cache collision is a verified persistent-state defect (host tests from prior checkpoint); memory-pressure thresholds and texel-view retirement scan predate the cumulative changes. No source evidence justifies blanket rollback of these safeguards. Latest actual capture SHA256 4f33d7a61a0221f888479d08cd993d75e195da060cf530ee775eadc315c9eb4e. Reopened archive and confirmed large unexplained pool-finalize windows, but no stage-specific retirement timing or exact nested lookup counters.
- Still OPEN: exact device performance attribution among guest rewrite, shader changes, pool lookup, presentation scheduling, and residual finalization. No adb, no physical Xclipse, no matching previous faster build/capture in accessible files; full native/Android workflow not verified. Host tests are insufficient to satisfy hard FPS gate. Do not merge or release until matched device runs pass. Candidate with FP rollback requires full shader re-export; preserve existing working APK and saves.
