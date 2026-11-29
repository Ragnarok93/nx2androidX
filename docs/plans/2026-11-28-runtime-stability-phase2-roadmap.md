# Runtime stability and sustained performance, Phase II

Branch `fix/ffr-performance-audit-20261128`. Audited runtime
`d08eb6ef5152d1f1f031ad2469d2c6555061b142`. Initial remote HEAD
`73db68d03734695772afefeba0d6b470be1df7c0`. Primary target is FFR 1.0.1 on
the 8 GB Galaxy S25 FE, Exynos 2400/Xclipse 940 and RADV Mesa 27.0-devel.
Begin acceptance with internal resolution scaling Off. Preserve runtime-only
upgrades unless a demonstrated shader ABI incompatibility requires recompilation.

## Checkpoint protocol

Read this roadmap, the [journal](2026-11-28-runtime-stability-phase2-progress.md)
and the [handoff](2026-11-28-runtime-stability-phase2-resume.md) at resume. Fetch and
verify the remote head. Compare local HEAD, status and outstanding CI to the
recorded history before continuing with the first eligible unfinished action.
Update all three records before each subtask, at significant findings, after
meaningful changes and validation (including failures), at handoff/blockers
and before ending a turn. Checkpoint coherent tested changes to the existing
branch with a fast-forward and verify the remote ref. Preserve incomplete
investigation as docs or a separately identified work-in-progress checkpoint.
A checkpoint SHA for the current journal entry is the commit that introduced
that entry. Record the literal SHA in the next entry once it is known.

Use `[ ]` not started, `[~]` in progress, `[!]` blocked, `[?]` implemented
with validation pending and `[x]` complete against the stated criteria.
Track host, native CI and hardware independently. Initial unqualified rows
have no Phase II implementation commit and all three validation gates pending.
Source paths named by basename are under `nxnative/dm/android` except guest
HLE/loader and NVN code under `nxnative/dm/host` and `nxnative/dm/gfx/nvn`.

## Earlier work that carries forward

Keep the [Phase I journal](2026-11-28-sustained-runtime-performance-progress.md)
and the reconstruction and adaptive-flow plans. Preserve multi-waiter drain,
fixed-cadence protection, bounded acquire, retirement predicates, lifecycle
epochs, per-heap preflight/reservations and rollback, descriptor classification,
source-matched replay/presentation observations, display feedback and accepted
ADPF targets. M0 and M2 cover outstanding cross-stage timing and residual waits.
M3/M5 cover incomplete executed-work and productive CPU attribution. M6/M7
cover quality recovery and M8 covers remaining measured hot paths. M9 owns
the physical gates and signed artifact verification for this phase.

## Evidence to reconcile

The reported FFR failure is SIGSEGV at `main+0x142a0e0`, LR
`main+0x14864b4`, address `0x9c`, host TID `0x4dd3`, last source ticket
20044 with no fault-adjacent pipeline compilation. Reported symptoms include
60→40 FPS with temporary menu recovery, median submit/present latency near
7→20 ms and greater GPU work, 2514 resyncs over 32400 timing rows, historical
non-compilation stalls over 1 s, 50→25% flow reduction with unreliable recovery,
8.753 ms temporal work, and 90 created/91 destroyed pools with roughly 150 MB
in each direction, 476.1 ms destruction, 140.4 ms first-use backing and zero
slab/retained reuse. ADPF reportedly attributes almost all wall time to
CPU without GPU samples. M0.1 must establish archive/session attribution.
Missing frame TSV or runtime identity remains explicit.

## M0 — Evidence and instrumentation

### [x] M0.1 — Replay logs-only archive and report source availability

- Source: devtools/trace_runtime.py:main, report.
- Dependencies: Verified baseline.
- Implementation: Reproduce baseline error, then stream recognized records in isolated log segments. Preserve TSV results, describe clipping and missing evidence, and correlate only explicit per-session tickets.
- Regression: Logs-only, mixed archives, clipped and incomplete lines, colliding tickets and old TSV fixtures.
- Acceptance: Archive analyzed without fabricated source cadence, exact build attribution or cross-session joins.
- Risk: Rotation and retained startup can masquerade as independent launches.
- Implementation SHA: `fb3edbd2556d81532b7050e4f6bcb316302cbd02`. Validation: focused host 7/7 and primary ZIP replay passed. Native CI pending for integration. No device execution needed for the analyzer.

### [?] M0.2 — Identify loaded runtime, guest, driver and shader compatibility

- Source: gfx_vk_capture_session.inc, gfx_vk_runtime_identity.c, front_android.c, loader.c, DiagnosticArchive.java.
- Dependencies: M0.1.
- Implementation: Reuse runtime SHA and mapped ELF note; collect guest main build ID and shader compatibility at existing load boundaries. Export identity for logs-only and explicit captures.
- Regression: Identity helper and archive tests, older packs and unknown fields.
- Acceptance: Startup and every archive contain field-level identity or explicit unknown; compare loaded ELF ID to signed artifact.
- Risk: A builder revision and game runtime revision can differ.
- Phase II implementation SHA: `2f5d0e87375d2bea8c717bd4ba919b2b29fa5fcb`. Validation: focused ELF 2/2, DMSV 20/20, trace 7/7, TSV 1/1. Native CI and device/archive identity comparison pending.

### [?] M0.3 — Retain crash-adjacent evidence when normal export never runs

- Source: gfx_vk_capture_session.inc:capture_scale_replay, gfx_vk_dq.c, gfx_vk_present.c, hle_nvn.c.
- Dependencies: M0.2.
- Implementation: Publish bounded ticket, submission, lifetime, queue-wait and display records through existing capture ownership. Distinguish submit, complete, accept, display and retire. Prepare a bounded shared file at startup and publish fixed records without render-thread file calls. Handle torn records.
- Regression: Crash/torn writes, rotation, concurrent publishers, overflow and reused tickets.
- Acceptance: Useful committed tail after abrupt process exit, fixed footprint, no added GPU waits or blocking recorder I/O.
- Risk: Flush delay, process death and partial records.
- Initial SHA `2dd277c4d1a3fc61e3ca2a33fec16125218af3ff`; replay and pool additions in `92a75894be520d9d8b786d17e73bd88edd3f27f9`. Focused host process, archive, recorder, present and NVN tests passed. Native CI and device capture overhead pending.

### [!] M0.4 — Quantify diagnostic overhead and document ownership

- Source: gfx_vk_capture_session.inc, DiagnosticArchive.java, docs/ARCHITECTURE.md.
- Dependencies: M0.3.
- Implementation: Rate-limit repetitive records, measure matched Off, Performance and Detailed traces, preserve prior queue/source/display instrumentation.
- Regression: Host stress and matched device samples.
- Acceptance: Report p50/p95/p99 CPU and frame deltas, memory footprint and event completeness for all levels.
- Risk: Logging biases thread scheduling.
- Phase II SHA pending. Blocker: capture-capable Android hardware is unavailable. Next execute matched Off/Performance/Detailed runs and record frame, CPU and resident memory deltas.

## M1 — Guest RHI crash

### [!] M1.1 — Resolve fault instruction, caller and guest-thread map

- Source: nxnative/dm/tools/nso_asm.py, loader.c, hle_thread.c.
- Dependencies: M0.1; exact rewritten FFR 1.0.1 main or matching verified NSO and rewrite metadata.
- Implementation: Find the register behind 0x9c access, member, object type and caller provenance; match 0x4dd3 in same process.
- Regression: Map module offsets and build IDs; verify decoded instruction against registers.
- Acceptance: Traceable main+0x142a0e0 and LR main+0x14864b4 chain with precise missing inputs when blocked.
- Risk: An older NSO or differently patched module misidentifies the object.
- Phase II SHA pending. Blocker: matching rewritten main or verified same-build disassembly is absent. Registers and stack are available. Obtain the build ID and executable text at PC and LR-4. M1.2 remains independent.

### [?] M1.2 — Audit source-side object ownership and apparent-success paths

- Source: hle_nvn.c, gfx_vk_dq.c, gfx_vk_exec.c, gfx_vk_core.c, gfx_vk_present.c.
- Dependencies: M0.1; can run alongside M1.1.
- Implementation: Review initialization, async command/storage lifetime, window retire, pool alias/finalize, resource generations, sync, indirect writes and readback visibility. Record confirmed defects and hypotheses separately.
- Regression: Existing sync, window, retirement and descriptor tests, targeted source extraction.
- Acceptance: Each candidate mapped to ownership and caller contracts with source and trace evidence.
- Risk: Producer retirement does not imply GPU or guest readback completion.
- Phase II SHA is the exact async job publication commit (see journal). Host race RED/GREEN and sanitizer passed. Native, hardware and historical crash causality pending.

### [ ] M1.3 — Correct corroborated crash cause

- Source: M1.1-proven producer/consumer and M1.2 ownership sites.
- Dependencies: M1.1–M1.2.
- Implementation: Fix preserving guest NVN behavior; no null guard/draw omission, signal masking or forced serialization.
- Regression: Deterministic lifetime/thread tests, sanitizer where practical and matched FFR session.
- Acceptance: Old path reproduces regression, repaired path passes with no repeated crash in M9.3.
- Risk: Vulkan lifetime changes affect other drivers.
- Phase II implementation SHA: pending. Validation: host pending, native CI pending, hardware pending.

## M2 — Presentation and sustained FPS

### [?] M2.1 — Measure mandatory dependency work per output

- Source: gfx_vk_present.c:pace_desired, gfx_vk_present_admission.h, gfx_vk_replay_work.h.
- Dependencies: M0.1 and the existing replay work ledger. M3.1 extends the cost contract for all stages.
- Implementation: Replace global-cursor veto and repeated recent-scene charge with bounded ticket/serial-scoped remaining-work estimate; keep half-vsync offset.
- Regression: Unknown, already retired, delayed and unrelated submissions.
- Acceptance: Unrelated completion/submit does not change retired output readiness; no repeated charge.
- Risk: Split queues and unknown GPU execution.
- Phase II SHA `40608f39daa9e02ad414bf62d726efa9e6079970`. Focused tests passed for exact serials, partial estimate, and preserved offset. Integrated native/device and deeper cost-ledger validation pending.

### [?] M2.2 — Predict optional FG admission and correct real deadline after skipped slots

- Source: gfx_vk_present.c:present_one, gfx_vk_present_admission.h:dm_present_real_period, dm_framegen.c, lsfg_pacer.c.
- Dependencies: M2.1. Initial admission uses stable matching samples. M3.2 expands coverage to all executed batches.
- Implementation: Evaluate optional work before dispatch, maintain chronological prefix and mandatory real ownership. Count deadline suppression separately, preserve selected fixed multiplier.
- Regression: Fixed 2×/3×/4×, Adaptive, partial acceptance, WSI saturation and refresh.
- Acceptance: Real deadline independent of rejected optional slots that consumed no mandatory service; deterministic 60→40→60 recovery.
- Risk: Over-conservative estimates suppress healthy FG.
- Phase II SHA `e8f6582614ea70468bf24fa21aca108de1e9b97d`. Focused host tests passed. Integrated WSI, native CI and device acceptance pending.

### [ ] M2.3 — Classify residual long waits across software and WSI

- Source: gfx_vk_dq.c, gfx_vk_present.c, gfx_vk_display_feedback.h.
- Dependencies: M0.3; independent source audit after M0.1.
- Implementation: Preserve multi-waiter repair. Split source/entry/residency/record/submit/dependency/acquire/queue-lock/WSI/display/retire times. Probe menu-equivalent drain and delayed feedback.
- Regression: Recorder stress, integrated clock/queue/WSI trace and surface/refresh transitions.
- Acceptance: No host lost wake or hidden timing events; no unexplained device stall above 100 ms in M9.3.
- Risk: Injected WSI model cannot prove compositor behavior.
- Phase II implementation SHA: pending. Validation: host pending, native CI pending, hardware pending.

## M3 — Execution cost ledger

### [?] M3.1 — Specify shared execution versus output accounting

- Source: gfx_vk_source_budget.h, gfx_vk_replay_work.h, gfx_vk_recon_headroom.h, gfx_vk_flow_feedback.h.
- Dependencies: M0.1.
- Implementation: Use ticket, serial, epoch and generation. Represent unknown separately from zero. Track guest CPU/GPU, integrated/separate recon, FG seed/interpolation/warmup, present and waits without double charging or asserting exclusive GPU time.
- Regression: Delayed completion, stale epochs, ring wrap, overlapping pass spans.
- Acceptance: Each fixture attributes the intended source exactly once and reports incomplete evidence.
- Risk: Different owners publish asynchronously.
- Phase II SHA `3552e0c5b362f62160a6dfc9fddbb411004a92d7`. Focused host tests passed. Combined native CI, device and additional wait/display attribution pending.

### [?] M3.2 — Attach all executed FG and reconstruction costs regardless of WSI acceptance

- Source: dm_framegen.c, lsfg/, gfx_vk_present.c, gfx_vk_source_budget.h.
- Dependencies: M3.1.
- Implementation: Keep submitted/completed costs for rejected, partial, seed and transition batches, and consume underlying existing timing queries.
- Regression: Rejected outputs, graph swaps, seeding, disabled FG, timing holes.
- Acceptance: Cost survives WSI rejection, zero only for proven no work, bounded storage.
- Risk: Graph retirement and budget readers can race.
- Phase II SHA `3552e0c5b362f62160a6dfc9fddbb411004a92d7`. Focused host tests passed. Combined native CI, device and additional wait/display attribution pending.

### [~] M3.3 — Feed correlated costs to existing governors

- Source: gfx_vk_flow_feedback.h, gfx_vk_recon_headroom.h, gfx_vk_adpf_source.h, gfx_vk_present.c.
- Dependencies: M3.2.
- Implementation: Use one correlated ledger for LSFG, GSR 2, ADPF and pace observations; preserve owners and explicit confidence.
- Regression: Integrated deterministic traces with out-of-order sources and separate/integrated GSR 2.
- Acceptance: Consumers agree on source, generation and known cost; integrated GSR 2 counted once.
- Risk: Feedback delay can bias adaptive filters.
- Phase II implementation SHA: pending. Validation: host pending, native CI pending, hardware pending.

## M4 — Memory pools

### [?] M4.1 — Explain missed reuse and expensive pool destruction

- Source: gfx_vk_core.c:memory pool diagnostic, hle_nvn.c:nvnMemoryPoolInitialize/nvnMemoryPoolFinalize.
- Dependencies: M0.1.
- Implementation: Account by size, usage, alignment, memory type, origin, thread and retire ticket, separating creation, backing, synchronization and destroy.
- Regression: Repeated pools with lazy first-use, kept buffers, slab and dedicated origin.
- Acceptance: Known pool episodes explain reuse eligibility and critical-thread cost; compare 90/91 report under matched load.
- Risk: Legacy log lines lack per-pool provenance.
- Phase II SHA `15292d038a0f9a46d19e2cc6b71369a72cb4eb19`. Focused host passed. Further attribution/retirement and physical comparisons pending.

### [?] M4.2 — Defer backing retirement after all consumers

- Source: gfx_vk_core.c, hle_nvn.c, gfx_vk_exec.c, gfx_vk_tex.c.
- Dependencies: M4.1; M1.2.
- Implementation: Separate logical handle deletion from physical release using existing ownership and completed consumers. Trim incrementally subject to pressure.
- Regression: Stale handle/address, alias visibility, delayed transfer/compute/present, OOM rollback.
- Acceptance: No early reuse or blocking bulk deletion in tested critical paths.
- Risk: Aliased host mappings and dedicated memory.
- Phase II SHA `15292d038a0f9a46d19e2cc6b71369a72cb4eb19`. Focused host passed. Further attribution/retirement and physical comparisons pending.

### [ ] M4.3 — Reuse compatible backing within memory limits

- Source: gfx_vk_core.c, gfx_vk_memory.h or mapped heap owner.
- Dependencies: M4.2.
- Implementation: Apply bounded per-class limits and pressure trim with compatibility checks for mapping, protection, alignment and Vulkan requirements.
- Regression: Repeated alloc/free, fragmentation, low-memory trim and dedicated allocation exclusion.
- Acceptance: Report lower allocation/destruction and critical-thread latency at comparable or lower committed peak on 8 GB.
- Risk: Retained memory may crowd out reconstruction and FG.
- Phase II implementation SHA: pending. Validation: host pending, native CI pending, hardware pending.

## M5 — ADPF

### [?] M5.1 — Attribute productive CPU and intentional waits to hint participants

- Source: perf_android.c, gfx_vk_adpf_source.h, gfx_vk_exec.c, hle_nvn.c.
- Dependencies: M0.1; M3.1.
- Implementation: Audit registered TIDs and use sampled thread CPU for actual participants where available. Classify GPU/queue/lock/compile waits and intentional pacing.
- Regression: GPU-bound, CPU-bound, WSI and compile traces.
- Acceptance: No fabricated CPU demand from wall minus queue; unknown participants explicit.
- Risk: Partial participant coverage can understate demand.
- Phase II SHA `d31e6d92502aab10ca6e186531bf4d699126e34c`. Focused host tests passed. Native CI, device tuning and fuller CPU participant coverage pending.

### [?] M5.2 — Join valid ADPF reports across observed async latency

- Source: perf_android.c, gfx_vk_adpf_source.h.
- Dependencies: M3.3; M5.1.
- Implementation: Revisit four-source expiry, use bounded epoch-matched correlation, preserve target acceptance and compatible API fallbacks.
- Regression: Delayed/missing samples, target rejection/change, pause/resume.
- Acceptance: Only source-matched valid structured reports, supported fallback and no added wait.
- Risk: Old reports must never reach a new hint target/session.
- Phase II SHA `d31e6d92502aab10ca6e186531bf4d699126e34c`. Focused host tests passed. Native CI, device tuning and fuller CPU participant coverage pending.

## M6 — Adaptive Flow Scale

### [?] M6.1 — Explain downshift and recovery vetoes

- Source: dm_framegen.c, lsfg/, gfx_vk_quality_recovery.h.
- Dependencies: M3.3; M4.1.
- Implementation: Trace eight-ticket freshness, ten-second deadlines, heap/thermal, startup/rollback and acceptance pressure. Audit positive residual downshifts.
- Regression: Controlled cost excess, partial acceptance, stale samples and graph deadline.
- Acceptance: Every decision has a bounded reason and same-source evidence when known.
- Risk: New diagnostics can add per-frame overhead.
- Phase II SHA `de0013dec773066ebefe8a918f74f0300e18b9fd`. Focused host passed. Complete diagnostics, native CI, fairness and autonomous device recovery pending.

### [?] M6.2 — Use transaction-aware warm/cold recovery

- Source: dm_framegen.c, lsfg/, gfx_vk_quality_recovery.h.
- Dependencies: M6.1; M7.1 probe rules.
- Implementation: Release failed recovery ownership promptly. Permit verified post-retirement capacity for upward cold replacement, preserve reservations, manual modes and rollback.
- Regression: 50→25→50, pressure, startup allocation failure, delayed timing, competing recovery.
- Acceptance: Bounded healthy recovery, no third graph or oscillation in stress; no manual/fixed contract regression.
- Risk: Warm/cold estimates may differ from actual residency.
- Phase II SHA `de0013dec773066ebefe8a918f74f0300e18b9fd`. Focused host passed. Complete diagnostics, native CI, fairness and autonomous device recovery pending.

## M7 — GSR 2 and reconstruction

### [?] M7.1 — Use measured headroom and fair temporal probes

- Source: gfx_vk_flow_budget.h, gfx_vk_flow_feedback.h, gfx_vk_recon_headroom.h, gfx_vk_quality_recovery.h.
- Dependencies: M3.3; coordinate M6.2.
- Implementation: Use 20% only for nominal initialization, distinguish unknown cost, real overload, resources, history and contention. Bound cooldown and give both recovery owners a turn.
- Regression: Repeated same-workload fallback/recovery, delayed timing and competing FG.
- Acceptance: GSR 2 autonomously returns under sustained headroom without menu or setting change.
- Risk: Speculative probes can disturb base cadence.
- Phase II SHA `be712e421d1bdf2949cfe35bfa676a17cc9fb3b6`. Focused host passed. Fair probe coordination and complete measured/device headroom acceptance pending.

### [ ] M7.2 — Verify reconstruction and composition contracts

- Source: gfx_vk_present.c, gfx_vk_exec.c, tests/run_reconstruction_host.py.
- Dependencies: M7.1; can baseline before M7.1.
- Implementation: Validate actual input/output, guest-integrated vs presentation, composition/UI, single sharpening and real-only history across modes/targets.
- Regression: Numerical Vulkan, legacy packs, handheld/docked, 1080p/1440p/2160p.
- Acceptance: All backends preserve geometry/order and expected sharpening; failures explicitly identify resource limits.
- Risk: Software driver does not cover Samsung/Adreno behavior.
- Phase II implementation SHA: pending. Validation: host pending, native CI pending, hardware pending.

## M8 — Pipeline and replay efficiency

### [?] M8.1 — Profile demand and prewarm coverage

- Source: gfx_vk_shader.c, gfx_vk_prewarm_admission.h, gfx_vk_exec.c.
- Dependencies: M0.3 or existing counters.
- Implementation: Measure twelve-source quiet gate and 500 ms hold, key coverage, graphics and compute startup starvation and mandatory contention.
- Regression: Synthetic demand bursts, cache compatibility and representative trace.
- Acceptance: Quantified demand/prewarm hit and wait distributions before gate changes.
- Risk: Synthetic compile cost may understate driver stalls.
- Phase II SHA `c3465a1349536cc40e3d0399bca84c6448fa7c31`. Focused host passed. Live gate and native CI validation pending.

### [ ] M8.2 — Optimize measured replay hot paths

- Source: gfx_vk_exec.c, gfx_vk_shader.c, gfx_vk_core.c, gfx_vk_tex.c.
- Dependencies: M8.1; M1.2.
- Implementation: Bound and prioritize prewarm with compatible persistent keys; optimize only measured hot paths across hash, descriptor, binding, recording, barriers and transfers. Retain cached reflection classifications.
- Regression: First-use correctness, descriptor generation/invalidation, queue ownership and real Vulkan hazards.
- Acceptance: Matched CPU improvement without stale descriptors, omitted draws or unproven barrier deletion.
- Risk: Aggressive speculation or invalid persistence.
- Phase II implementation SHA: pending. Validation: host pending, native CI pending, hardware pending.

## M9 — Validation and delivery

### [?] M9.1 — Run integrated host/native and shader validation matrix

- Source: tests/, devtools/, .github/workflows/resolution-scaling-validation.yml.
- Dependencies: Applicable M0–M8 commits.
- Implementation: Exercise software timelines, sanitizer, SPIR-V and real Vulkan plus 30/40/60, all FG modes, flow modes and reconstructors.
- Regression: Full unittest discover plus workflow jobs and mixed workload deterministic traces.
- Acceptance: Separate host/native results recorded with exact commands/checkpoint; no unexplained regression.
- Risk: Toolchain availability and workload parity.
- Phase II receipt/trace change `ed67b6be7320f93966dcc522cc223a217183fd26`; verify the subsequent async ownership code's exact run. Focused host passed. Full suite and exact CI in progress.

### [~] M9.2 — Verify signed APK and installed update compatibility

- Source: .github/workflows/android-apk.yml, packaging/android-apk/signing-cert.sha256, porter/runtime_update.py.
- Dependencies: M9.1.
- Implementation: Build trusted branch workflow with existing secrets; verify expected certificate, artifact digest, Git SHA and runtime ELF ID, and legacy compatible runtime-only path.
- Regression: Actions artifact, apksigner and readelf; runtime upgrade regression.
- Acceptance: Exact success run, artifact identity and matching loaded runtime; no tag/release required.
- Risk: Builder and installed runtime SHA can diverge.
- Phase II receipt/trace change `ed67b6be7320f93966dcc522cc223a217183fd26`; verify the subsequent async ownership code's exact run. APK/ELF checks added to workflow. Wait for exact workflow and artifact receipt.

### [!] M9.3 — Complete physical acceptance and matched before/after assessment

- Source: devtools/trace_runtime.py, device harness, progress journal.
- Dependencies: M9.2 and physical devices.
- Implementation: Capture matched 60-minute gameplay, Xclipse RADV/Samsung where supported, Adreno 650/newer and handheld/docked. Exercise mode matrix at comparable settings with initial internal scaling Off.
- Regression: Matched gameplay and capture review, all supported modes.
- Acceptance: No repeat crash or progressive source collapse, no unexplained >100 ms non-loading stalls, <1% steady resync target, bounded memory/queue, autonomous flow/GSR 2 recovery and correct graphics; report p50/p95/p99, stalls, throughput, queue age, churn, timing completeness and recon residency.
- Risk: Logs-only baseline cannot supply missing percentiles; physical access and matched runtime identity required.
- Blocked on exact signed build and access to Xclipse/Adreno devices with the matching game and workload. Next run the 60-minute matched matrix and record the required before/after statistics.
