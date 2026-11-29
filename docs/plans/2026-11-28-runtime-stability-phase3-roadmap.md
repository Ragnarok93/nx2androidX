# Runtime stability Phase III roadmap

Branch `fix/ffr-performance-audit-20261128`; start `9948642c1fe0651ef44f86188b84eb5f21fff491`. Tested runtime d31e6d92502aab10ca6e186531bf4d699126e34c, ELF aee4b98ab20bbef1 (verified against attached archive frame header and same-run startup). Phase II journals remain authoritative for existing changes. Use one checkpoint per subtask, record failing invariant, red/green test, commands/exit codes/skips, commit and remote verification; update resume before long operations. Statuses OPEN, IN PROGRESS, IMPLEMENTED, HOST VERIFIED, NATIVE VERIFIED, DEVICE VERIFIED, BLOCKED. Blocked evidence/device gates do not stop independent host work. Source paths below relative to nxnative/dm/android unless otherwise stated; hle_nvn.c is dm/gfx/nvn. Tests listed are required behaviors, not execution claims.

| Task | Status | Source | Dependencies | Test and acceptance |
|---|---|---|---|---|
| M0.1 | IN PROGRESS | Git, Actions, build.py, loader, shader startup | baseline | Exact runtime, builder signer, guest and DMSV identity separated |
| M0.2 | IN PROGRESS | devtools/trace_runtime.py; tests/test_trace_runtime.py | M0.1; archive recovered | Replay 185945 archive, per-session independent summaries, source and display, FG, pool, ADPF and drop fixtures |
| M1.1 | IN PROGRESS | hle_nvn.c job_push/present_complete/acquire/window finalize | M0.1 | Extend present ticket test: concurrent producer, delayed completion, replacement, cancellation; no stale objects |
| M1.2 | IN PROGRESS | hle_nvn.c QueueWaitSync/SyncWait/QueueFenceSync; gfx_vk_dq.c | M1.1 contract audit | Unresolved sync and concurrent replay tests; distinct CPU/GPU/WSI/display, no device idle |
| M1.3 | BLOCKED | Matching guest main and crash producers | M0.1; executable unavailable | Exact PC/LR instruction, register, caller/object; source audit independent |
| M2.1 | IN PROGRESS | gfx_vk_core.c zcf/slab/pool_back/pool_copy_back/pool_find/mtl_pool_del; hle_nvn finalize | M0.2 for capture | Per-pool sizes, mapping/lock/retirement/pressure attribution |
| M2.2 | IN PROGRESS | zcf_take/put, slab, class budgets | M2.1/M1 | Compatible retired reuse only, exact extents, alignment/import restrictions, pressure and eviction tests |
| M2.3 | IN PROGRESS | pool_back/copy_back, g_lazy_mu, nested pool index | M2.1/M1 | Nested aliases, visibility, logical finalization, transactional mapping tests |
| M2.4 | IN PROGRESS | Physical retirement worker and pressure trim | M1/M2.1 | Exact fences and bounded active/reusable/retired bytes; no critical-path driver destruction |
| M2.5 | IN PROGRESS | g_pool_gen, descriptor memoization in core/exec | M2.2/M2.3 | Generation-safe dependency invalidation, recycled slot/alias tests |
| M3.1 | IN PROGRESS | gfx_vk_present.c pace_desired/dependencies_remaining/poll/present_one/window/enqueue | M0.2 for capture | Source-correlated cause classification including RCAS/WSI/lock/display/pacing |
| M3.2 | IN PROGRESS | gfx_vk_pace_policy.h, gfx_vk_replay_work.h, present admission | M3.1 | Measured remaining costs, uncertainty, no double charging or ownership changes |
| M3.3 | OPEN | Present clock, bounded phase recovery | M3.2 | 60→40→60, 30/40/60 at 60/90/120 Hz; real first, bounded latency |
| M3.4 | OPEN | Menu/redraw, epoch, queue, ADPF and graph reset | M3.1/M3.3 | Deterministic menu-equivalent recovery, autonomous recovery |
| M4.1 | OPEN | gfx_vk_exec.c, gfx_vk_prewarm_admission.h | M0.2 for capture | Exact missing keys, first use vs persisted miss vs duplicate contention; 735.4 ms burst |
| M4.2 | OPEN | Pipeline manifests, cache/key ownership and bounded preparation | M4.1 | Same-key exclusion, compatibility, no omitted draws, RCAS slider no variants |
| M4.3 | OPEN | Replay descriptor/binding/key/alias/pass/record/submit paths | M2/M4.1 | Measured hot-path improvements, preserve barriers |
| M4.4 | OPEN | gfx_vk_dq.c, guest/driver/OS waits | M0.2/M3.1 | Attribute 355.2 ms noncompile stall independently |
| M5.1 | OPEN | dm_framegen.c, gfx_vk_fg_cadence/governor/coordination/pressure/timing.h, source_budget | M3.2 | Workload-aware admission, real throughput protection; fixed multiplier unchanged |
| M5.2 | IN PROGRESS | dm_fg_shadow_present/governor_observe | M5.1 | No-submit gaps, seed/rejected output and source-only re-entry probes; independent backoffs |
| M5.3 | OPEN | Adaptive flow graph profitability and recovery | M5.2 | 50→25→50, rollback, exact heap reservations, cold replacement |
| M5.4 | OPEN | Per-heap eligibility, thermal/memory restriction | M2/M5.3 | No aliased heap summation or safeguard bypass |
| M5.5 | OPEN | LSFG RCAS placement, history, budget | M7.1–M7.5 | Real/generated consistency; no double pass or needless graph rebuild |
| M6.1 | HOST VERIFIED | gfx_vk_recon_headroom.h, gfx_vk_source_budget.h, present_window | M0.1 source audit | Exact executed seed/no-submit vs unknown, ticket/serial/geometry/epoch match; headroom and output fixtures |
| M6.2 | IN PROGRESS | gfx_vk_flow_budget.h/spatial.h and temporal owners | M3.2/M6.1 | Complete mandatory residual and conservative uncertainty; no arbitrary cap removal |
| M6.3 | OPEN | gfx_vk_quality_recovery.h, FG and temporal owners | M5.2/M6.2 | Fair owner-aware pending/admission/cancel/timeout/backoff; safety reductions immediate |
| M6.4 | OPEN | Temporal history and fallback contracts | M6.1/M7.4 design | Unique real frames, accurate motion/depth/exposure, no FG/RCAS feedback |
| M7.1 | IN PROGRESS | gfx_vk_spatial.h, reconstruction.h, spatial_upscaler.h, present/exec.c, RCAS shaders | M0.1 | Independent RCAS ownership with all 5 backends, FSR1 EASU alone, intrinsic filter/license preserved |
| M7.2 | IN PROGRESS | Graphics settings parsing/persistence and strength mapping | M7.1 | Independent toggle, saved 0–100%, Off/zero no pass; legacy migration |
| M7.3 | IN PROGRESS | Android overlay, builder/export settings (locate paths) | M7.2 | One UI/Material3, visible inactive slider, live changes, restart/driver/upgrade persistence |
| M7.4 | OPEN | Reconstruction→RCAS→LSFG→present; replay/composition exceptions | M7.1/M6.4 design | Correct color/encoding; no history/host UI/recursive redraw sharpening |
| M7.5 | OPEN | Direct-source RCAS, staging and fusion | M7.4 | Software Vulkan reference equivalence, no identity blit, cached allocations/pipelines |
| M7.6 | OPEN | Output target grid, resolution and orientation | M7.5 | Native/Auto/720/1080/1440/2160, super/downsampling, pressure and no 1080 cap |
| M7.7 | OPEN | Scene-source discovery and pre-enlargement reconstruction | M7.1/M7.4 | Lower-res docked scene fixture; guest composition retained; native sharpening not upscaling |
| M7.8 | OPEN | Internal scaling and adaptive source clock | M7.6/M7.7 | Pre-LSFG FPS only, viewport/scissor/dispatch/depth/UI correct; RCAS independent |
| M7.9 | OPEN | Capture producers and trace analyzer | M7.4/M7.5 | Requested/effective RCAS/backend, strength, dimensions/formats/encoding, execution/direct/staged/fused/time/bytes/reason/count/ticket/epoch/LSFG; no double charge |
| M7.10 | IN PROGRESS | Host and software Vulkan RCAS reference tests | M7.1–M7.9 | All 5 backends, Off/On, 0/25/50/75/100, toggle/switch/fallback, low memory, lifetime, migration, reference quality |
| M8.1 | OPEN | perf_android.c, gfx_vk_adpf_source.h, worker accounting | M3/M5/M6/M7 | Active CPU vs wall/wait, participant/source generation, no overlapping double charge |
| M8.2 | OPEN | Sustained thermal/memory cost | M2–M7 | Reduce workload not safeguards; report RCAS failures without preference change |
| M8.3 | OPEN | Diagnostic Off/Performance/Detailed | M0.2/M8.1 | Bounded records, crash-tail durability, matched overhead measurements |
| M9.1 | OPEN | test_vk_source_pipeline_trace.py, focused suites and software Vulkan | M1–M8 | Actual helpers, source recovery, pool churn, tickets, missing timing, WSI rejection, recovery contention, RCAS and lifecycle; ASan/UBSan/TSan limitations |
| M9.2 | BLOCKED | Primary FFR 1.0.1 RADV Xclipse; Samsung/Adreno650 Turnip | M9.1; no device access | 30/40/60, handheld/docked, FG Off/2x/Adaptive plus 3x/4x, 5 backends, RCAS, flow/internal scale, outputs, cold/warm, 60 min primary cases |
| M9.3 | OPEN | Android CI, runtime/shader ABI and installation upgrade | M9.1 | Exact-head signer/hash/Git/ELF/SPIR-V, preserve saves/settings/driver, no unnecessary recompile |
| M9.4 | OPEN | Final report | M9.1–M9.3 | Before/after distributions and exact SHA/artifact, remaining limitations |

Device objectives where eligible: source FPS within 5% of target, stable resync <1%, warmed long frames <100 ms except documented transitions, median CPU replay <5 ms where attainable, busy-second destruction <50 ms, eligible FG coverage >95%, safe bidirectional flow recovery, affordable GSR2 active, no RCAS dispatch Off/0%, native RCAS cheaper than old staged path, 60 minutes crash-free per primary configuration. No title hacks, global idle waits, invalid reuse, hidden fallback, fabricated timing or generated FPS. RCAS is real reference RCAS with independent toggle and saved strength; no forced FSR1 sharpening, double execution, history contamination or 1080p cap. Preserve thermal/memory protection and Phase II integration.

## Verified integration baseline

Checkpoint 18 `d6fcafd2a2b5908f571bed29fa506dcba41b33fe` passed Actions run 46218206063. The signed builder has the matching runtime source stamp, and the independently linked native smoke runtime has ELF build ID `05f6ad2bca1997d8`. See the progress journal for artifact identity. This verifies the integration checkpoint. M0.1, M1.1 and M2.1–M2.5 remain IN PROGRESS against their full acceptance criteria. M1.3 and M9.2 remain BLOCKED on matched historical executable evidence and device access, respectively.

M2.2/M2.4 checkpoint 20 adds ordinary pending and slab allocation-size telemetry. Both milestones remain IN PROGRESS. Active-pool accounting, slab growth/pressure policy and exact per-resource last use remain open.

M1.2 checkpoint 21 starts with the Android replay wait clock and finite deadline invariant. Queue dependency registration and command-buffer waits remain open.

M3.1 checkpoint 22 adds source-ticketed acquire rejection and pacing estimate/rebase observations. M0.2 also reports source-table correlation separately for each log. Acceptance remains IN PROGRESS until correlating replay, presentation and reconstructed/FG stage timing and running the original analyzer replay.

M3.2 checkpoint 23 replaces the unconditional output GPU allowance with bounded matching output samples. Replay and asynchronous dependency allowances still need measured attribution. M3.2 remains IN PROGRESS.

M2.5 checkpoint 24 removes movable pool slot pointers from CPU shader address translation. GPU replay pointer and descriptor ownership still require verification.

M7.1–M7.3 checkpoint 25 adds the independent RCAS preference and initial native/GSR1 paths. Guest-integrated placement, direct native reads, independent GPU/byte diagnostics and reference comparisons are outstanding.

The checkpoint 25 software Vulkan probe lacked the new saved-strength accessor. Checkpoint 26 restores the probe's link and extends its Off/On image checks. M7 remains IN PROGRESS.

Checkpoint 27 aligns the remaining Graphics fixtures with the RCAS toggle. The standalone Vulkan RCAS probe passed checkpoint 26. Native/APK integration remains pending.

Checkpoint 28 also covers the Graphics configuration with renderer scaling unavailable. The RCAS row remains available in that configuration.

OGRESS.

M5.2 checkpoint 29 allows source-only intervals to retire already-submitted FG timing. Upward source-only probes, timing-unavailable behavior and independent backoff still require work.

## Checkpoint 30 — atomic quality recovery admission (post-upstream integration)

Resume merged performance HEAD cca12bcde1404c559fccc7aa73426cf83e1f315d; upstream sync branch retained at the same baseline. Integration runs 46306930815 and 46307150437 pending signed Android acceptance at initial check; both Vulkan jobs passed 46306930815. No further optional donor expansion in Phase III. M6.3: old independent fg_busy CAS and until_ns CAS permit the temporal owner to write a lease after FG preflight publishes busy, then refuse its own request while FG refuses upon seeing the new lease. Neither owner wins, cooldown consumed. Serialize busy/deadline as a single small CPU mutex transaction, trylock for quality-increase admission, mandatory busy and hold publications use short lock; no graph work/external calls/GPU waits under lock. Preserve exact monotonic deadlines, saturation and expiry, hold duration, emergency/downward policy, source budget and fixed multipliers. Existing core owner explicitly initialized; same public API, existing assertions retained.

Local /tmp/nx2a-recovery30, exact old header 02efbd67d226598d69842c9a500efdb99e621526. First unforced 30000-round test passed (race not reproduced); deterministic scheduling seam around old CAS sites then RED `python3 -m unittest discover -s tests -p test_vk_recovery_race.py -v` exit 1, round 0 FG=0 temporal=0. GREEN identical command exit 0, 30000 concurrent iterations on real new helper without CAS hook invoked, 0.514s. Existing expiry/overflow/hold/FG startup and simultaneous temporal tests also pass: `python3 -m unittest discover -s tests -p 'test_vk*recovery*.py' -v` 2 tests OK in isolated local directory (not full repository), 0.574s, strict compiler warnings. Header 71a2004895e25cf1670f733a4a11720480612504; new test 777dff9960c434ba2e02be7ec126ecde7bc76ceb; updated previous test 8ad4060ac89201b68971439428d254e5948d7483. Supplementary TDD reference unavailable. No local complete Android link, actual frame pacing measurement, sanitizers or physical-device acceptance. Mandatory publications can briefly contend on CPU mutex; measure actual cost. Fair owner pending/cancel/timeout/backoff, failed probes after admission and safety-reduction ownership remain open; no full M6.3 promotion. Next verify exact candidate CI and address temporal/FG admission rollback and ownership, then remaining M1/M3/M5/M7 milestones. No builder playback changes.

## Checkpoint 31 — transactional temporal recovery admission (M6.3)

Resume 73decdf8f6505f5fe4b0f73fce17f16494b64b02 on fix/ffr-performance-audit-20261128. Merged candidate runs 46306930815 and 46307150437 completed all three jobs SUCCESS. Checkpoint 30 run 46307682692 both Vulkan jobs passed, Android still running at check. The temporal path previously consumed a 4000 ms lease and cleared overload cooldown before checking resource/format/timing readiness or recording/submitting. This falsely blocks FG and clears the recovery opportunity on a failed attempt. Introduce present-owner tentative temporal reservation; both FG begin and legacy claim exclude it, independent mandatory safety holds remain monotonic. Commit existing 4000 ms interval at successful temporal queue submission, cancel without modifying existing hold on failure/fallback. Read budget eligibility without mutating, invoke dm_flow_budget_allow only after successful temporal submit before publishing generation to timing metadata. Preserve resource defer, overload thresholds, history commit semantics, existing GPU fences/queue order and fixed FG multipliers. Common cleanup covers every post-reservation failure exit; fallback submission cancels. Host probe does not call Android recovery wrappers. Fair pending arbitration and actual device recovery remain open.

Local /tmp/nx2a-phase31 exact old header 71a2004895e25cf1670f733a4a11720480612504. RED python3 -m unittest discover -s tests -p test_vk_temporal_recovery_transaction.py -v exit 1, old immediate-claim adapter fails dm_quality_recovery_fg_begin(&p,103) after canceled preparation. GREEN same command exit 0, 1 test 0.066s strict C warnings/pthread, adapter removed from committed fixture, checks successful commit expiry, overlap rejection and preservation of independent hold. Exact new helper blob 94611b7c6d37a30edbe6273c4bf202edcbdc9cfc and test 3e03e96a35017c34cc48a14a6f6a11b1de965a02. Full spatial/native integration and original suite not executed locally (Git DNS unavailable); exact CI required. Supplementary TDD reference unavailable. No historical crash attribution, device acceptance or milestone promotion. Next verify CI and continue M1.1 backing ownership, M3 recovery, M5/M6 fairness and M7 direct RCAS. Phase III only, no donor expansion.

## Checkpoint 32 — reconstruction-allocation fixture integration repair

Resume b5c017a72cc723f7bcde2a76535082acbdae8e16. Merged baseline run 46307150437 and M6.3 checkpoint 30 run 46307682692 fully passed. Checkpoint 31 run [46308636082](https://github.com/Ragnarok93/nx2androidX/actions/runs/46308636082) passed both Vulkan jobs; APK job 141490129617 failed only test_vk_reconstruction_allocation.ReconstructionAllocation.test_mandatory_images_precede_optional_sharpening (1162 tests, one error, 13 skipped; 97.703s). Exact compiler diagnostic: label 'recovery_failed' used but not defined. The fixture extracted only the allocation block but omitted the new production cleanup label. Include the actual cleanup tail and a mocked temporal-finish callback at this external seam; preserve all prior assertions. Add mandatory allocation exhaustion cases with an admitted temporal attempt and without a reservation; require cancellation exactly once for the former, no cancellation for the latter. No production changes, no relaxed tests, no change to recovery policy or graphics behavior.

Local /tmp/nx2a-phase32, Python 3.13.5/GCC 14.2.0: python3 -m unittest discover -s tests -p test_vk_reconstruction_allocation.py -v reproduced the CI compilation error (exit 1, 0.062s), then passed (exit 0, 1 test, 0.082s) after repair including new assertions. Source excerpts match exact Git blobs 2a2bd6f122796b22fa5b2ddbe5743bf24da30898, 71c229b4d575b10d3895511e29da96fc9715527b, 8d728b088ad4c251bbd67046835a9a8434568721; old/new fixture hashes 32b5d3721031d3e473dc3ff870724c21e02d5270 / 33f40c681e06680f027adf2902bf4e679a6fc0aa. Local reproduction used copied production excerpts, exact reconstruction-limits header, and only enum declaration from spatial_upscaler.h; not full checkout or Python 3.14, no full TDD behavioral red claimed for test-only repair. Full CI and device validation pending. No changes to milestone status. Next verify exact CI, then M6.3 owner fairness and rollback (including explicit safety transitions), M3.3/M3.4 autonomous pacing recovery, M7 direct universal RCAS and M1 lifetime work. Preserve upstream integration and export-only boundary.
