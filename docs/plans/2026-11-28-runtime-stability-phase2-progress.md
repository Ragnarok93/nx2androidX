# Phase II progress journal

## 2026-11-28 18:02 CST — roadmap and M0.1 start

- Branch `fix/ffr-performance-audit-20261128`. Starting SHA
  `73db68d03734695772afefeba0d6b470be1df7c0`. Checkpoint SHA is the commit
  containing this entry. Verified remote via connector and
  `git ls-remote https://github.com/Ragnarok93/nx2androidX.git refs/heads/fix/ffr-performance-audit-20261128`.
  Clean checkout matched the remote before edits. Audited runtime
  `d08eb6ef5152d1f1f031ad2469d2c6555061b142` is its direct parent.
  This checkpoint is planned as a fast-forward of the verified branch.
- Read agent instructions, architecture, prior reconstruction/flow plans and
  the Phase I journal. Inspected `devtools/trace_runtime.py:main`, capture
  identity, and the workflow trigger filters. The existing summary exits
  when no frame TSV exists. This explains the current tooling gap.
- Retrieved `nx2android-render-diagnostics-20261128-174212.zip`. Executed
  `unzip -l ../evidence/nx2android-render-diagnostics-20261128-174212.zip`
  and `sha256sum ../evidence/nx2android-render-diagnostics-20261128-174212.zip`.
  Nine members include rotated logs, a retained startup prefix, metadata
  and archive status. There is no `scaling_frames.tsv`. Archive SHA-256
  `781628475c512b7fac29ba9f210c0814fa153f96cd5e1fd09a20730dbcd2bc2b`.
  Preserve the archive outside Git.
- Actions run [46200328626](https://github.com/Ragnarok93/nx2androidX/actions/runs/46200328626)
  reports success for host/SPIR-V, software Vulkan and APK jobs. APK artifact
  `15285920380` is listed and unexpired at inspection. Artifact contents,
  certificate and installed crash runtime remain unverified. This docs-only
  diff is outside the Android build's path filters.
- Baseline `python3 -m unittest discover tests`: 706 run, 69 skipped,
  40 errors and 3 failures. Errors report missing `lz4`, `capstone`,
  Python zstd support and `javac`; texture alias failures report
  `LeakSanitizer does not work under ptrace`. Full output is available
  locally in `../phase2-baseline-tests.log`. No Phase II validation gate
  is complete. Retry with the Python dependencies and JDK available; run
  leak detection separately in an environment that supports it.
- The roadmap, journal and handoff are established. M0.1 is in progress.
  All other subtasks are open. Clipped logs and reused tickets make
  cross-session joins unsafe. Recover evidence independently per segment.
- Next: run `python3 devtools/trace_runtime.py ../evidence/nx2android-render-diagnostics-20261128-174212.zip`
  on the baseline and inspect this build's log producers before extending
  `main` and `tests/test_trace_runtime.py`. Record focused and native CI results independently.

## 2026-11-28 18:06 CST — M0.1 baseline failure and evidence boundaries

- Starting roadmap checkpoint `6b83ab247d7f3bbb55d07c8405ea14af3ab7d08d`
  confirmed on the remote. Resulting checkpoint SHA is the commit containing
  this entry. Work remains on the Phase II branch.
- Ran `python3 devtools/trace_runtime.py ../evidence/nx2android-render-diagnostics-20261128-174212.zip`.
  Exit 2, `trace_runtime.py: error: no scaling_frames.tsv`. Inspected
  `DiagnosticArchive.java` and `gfx_vk_present.c` log producers plus archive
  log members with Python zipfile and regex. The crashed `log.prev.txt` is
  an 8 MiB clipped tail, with the 64 KiB startup prefix separately stored.
  `log.txt` is a different run. A common driver does not prove a common
  runtime. The archive metadata has a driver label and capture settings
  but no runtime SHA or ELF build ID.
- The crash tail alone confirms fault address 0x9c, PC main+0x142a0e0, LR
  main+0x14864b4, host TID 0x4dd3 and last logged replay source 20044. The
  RHIThread guest record has handle 0x1018 without a demonstrated link to
  faulting TID. The cumulative counter is 2514/32400 (7.76%) and an
  8.753 ms GSR 2 fallback observation is present. The zero-reuse 90/91
  pool window is in `log.prev.2.txt`; a 1012.4 ms submit/present sample
  with 5.5 ms GPU and no new pipelines is in `log.prev.3.txt`.
- No code or CI validation yet in this entry. Next implement independent
  log-member summaries in `devtools/trace_runtime.py` and run
  `python3 -m unittest discover -s tests -p test_trace_runtime.py -v`.
  Source cadence, executable identity and crash causality are still open.

## 2026-11-28 18:09 CST — M0.1 analyzer and primary replay

- Parent `6b83ab247d7f3bbb55d07c8405ea14af3ab7d08d`. Resulting SHA is
  this entry's Git commit. Changed `devtools/trace_runtime.py`
  (`log_report`, `summarize_display`, `archive_report`, `main`) and
  `tests/test_trace_runtime.py`. Kept the JSON list and legacy TSV
  summaries, adding p99 and independent log records. Excluded a partial
  trailing line and marked clipped heads. Joined explicit WSI/CPU source
  tickets locally within each log member, refusing ambiguous replay rows.
  Recorded available evidence without imputing full source cadence, GPU
  retirement, or startup identity from another member. No runtime change.
- Focused RED `python3 -m unittest discover -s tests -p test_trace_runtime.py -v`:
  two new tests failed with `AttributeError: module 'devtools.trace_runtime'
  has no attribute 'archive_report'`. Final GREEN: 7/7 passed. Same
  archive replay command as above returned 0 with five independent log
  segments. `git diff --check` passed.
- Crash tail: 18,051 real and 11,053 generated display feedback rows,
  with 18,050 and 11,052 ticket-matched replay observations respectively,
  and 45 ADPF rows without GPU samples (median CPU estimate/wall ratio
  99.998%). The counter reports 2,514/32,400 resyncs, 7.76%. The only
  retained 8.753 ms GSR 2 observation, measured source 18123, was logged
  at source 18125 while GSR 1 was active. Flow graph activations were
  45→40→35→30→25%, with no upward activation logged in the crash tail.
  The 90/91 pool window and one-second submit/present stalls are from older
  members. No exact source FPS or full-session latency distribution can
  be recovered from these log counters or retained display records.
- Installed Python host dependencies in a scratch venv and launched
  `ASAN_OPTIONS=detect_leaks=0 ../phase2-venv/bin/python -m unittest discover tests`
  to isolate the baseline sandbox issue. Leak checks remain outstanding.
  Full retry and exact-head Actions results pending. No hardware test run.
- M0.1 host acceptance verified against the archive and fixtures. M0.2
  starts next. Driver metadata is present in the retained startup prefix,
  but the installed crash runtime SHA, ELF, guest and shader identity
  remain incomplete. Next inspect startup/load producers in
  `front_android.c:host_start_common`, `gfx_vk_core.c`, `loader.c`, and
  `gfx_vk_capture_session.inc`, then run `test_vk_runtime_identity.py`
  and `test_standalone_diagnostics.py` through unittest discovery.

## 2026-11-28 18:10 CST — M0.2 identity boundaries

- M0.1 pushed as `fb3edbd2556d81532b7050e4f6bcb316302cbd02` and
  tracked origin was clean. Actions 46204926562 is in progress for that
  exact commit. The 73db68d baseline Actions run 46200684292 succeeded.
- Host retry `ASAN_OPTIONS=detect_leaks=0 ../phase2-venv/bin/python -m unittest discover tests`:
  933 run, 20 skipped, 4 errors, all `FileNotFoundError: 'javac'`.
  Python dependencies are now installed locally. Native CI and leak checks
  remain separate gates.
- `build.py:compile_one` passes the runtime source SHA only to
  `gfx_vk_exec.c`. `capture_scale_write` writes the SHA and mapped ELF
  build ID only after a successful frame-table export. `host_preload`
  owns module loading, with the guest's NSO build-ID prefix available
  immediately after `load_modules`. Shader compatibility evidence belongs
  at `vk_shaders_open` after index validation. The selected Vulkan driver's
  ID, version, UUID and properties log already belongs to `vk_init`.
- Next: emit identity at these existing startup/load boundaries. Keep the
  DMSV version separate from translator identity and legacy-pack
  compatibility. Preserve normal capture headers and use the existing log
  retention path so crash exports can recover startup data independently
  of a completed frame table.

## 2026-11-28 18:12 CST — M0.2 startup identity implementation

- Parent `fb3edbd2556d81532b7050e4f6bcb316302cbd02`. Resulting SHA is
  this entry's Git commit. `build.py:compile_one` stamps Android host
  bootstrap with the existing source identity. `host_preload` logs
  the runtime Git/ELF before module loading and the loaded main module's
  NSO ID prefix afterward. `vk_shaders_open` reports the accepted DMSV
  version after the existing index validation. Driver physical-device
  provenance remains in the existing `vk_init` log. The logic does not
  change bundle layout, runtime update rules, or recreation of pipelines.
- `trace_runtime.py:archive_report` now records the matching startup
  member's identity as a separate field for clipped runs. The archive
  producer creates that startup prefix from the same open log file.
  Older rotated sessions still cannot contribute any identity to the
  crash, and the actual regression ZIP still lacks exact runtime SHA/ELF.
  The DMSV version measures container compatibility. It does not identify
  a translator revision or prove shader semantics.
- Focused `python3 -m unittest discover -s tests -p test_vk_runtime_identity.py -v`
  passed 2/2. In scratch venv, `python -m unittest discover -s tests -p test_dmsv.py -v`
  passed 20/20. `python3 -m unittest discover -s tests -p test_trace_runtime.py -v`
  passed 7/7, capture-column unittest passed 1/1, supplied archive replay
  exited zero, `python3 -m py_compile nxnative/dm/android/build.py` and
  `git diff --check` passed. Standalone diagnostics discovery ran one
  passing case and skipped Java archive validation because javac is
  absent. `apt-get download openjdk-21-jdk-headless` exited 100 with
  `Unable to locate package`.
- M0.2 remains implemented with validation pending. Native signed APK,
  live archive identity, runtime artifact comparison and pre-initialization
  failures remain open. A launch that fails before a component is selected
  cannot supply its identity. Next M0.3: begin with `gfx_vk_dq.c` drain
  targets, `gfx_vk_present.c` source and output states, and `DiagnosticArchive.java`
  rotation policy. Design bounded asynchronous crash snapshots and test
  torn records before adding a publication path.

## 2026-11-28 18:13 CST — M0.3 recorder design and transfer correction

- Startup identity commit `2f5d0e87375d2bea8c717bd4ba919b2b29fa5fcb`
  triggered Actions 46205167060 (in progress). Its first publication
  truncated the architecture file during connector transfer. Restored
  the complete verified blob in `af9d6372c34d5c9e61c7ccbaebe7ca2227134c04`.
  The combined diff against `fb3edbd2` shows only the intended 10 added
  architecture lines. `git diff --check fb3edbd2` passed and the branch
  was clean. Future publication verifies each staged blob against Git
  before moving the remote branch.
- `present_enqueue` has the earliest available source stamp. The
  software FIFO releases ownership either from its worker or the
  synchronous fallback. `present_one` observes actual submit/WSI return
  and completion through an existing fence wait. `pace_poll` supplies
  display feedback independently. Existing full frame capture writes
  a TSV on export, so it can't retain the latest rows on abnormal exit.
- Implement a small opt-in process-local tail backed by a shared file
  prepared before rendering. Writers publish fixed records with atomic
  stamps and payload checks, no explicit per-record file calls or GPU
  waits. Old records are bounded; a writer never waits for a contested
  slot. Keep readiness, CPU queue retirement and WSI acceptance distinct.
  Retain each launch's tail separately. Validate corruption and process
  exit behavior with C/Python tests. Linux page-cache durability across
  process exit is the target. Device process death, memory pressure and
  diagnostic overhead still require physical validation.

## 2026-11-28 18:17 CST — M0.3 crash tail for presentation and recorder

- Parent `af9d6372c34d5c9e61c7ccbaebe7ca2227134c04`. Resulting SHA is
  this entry's Git commit. Added `crash_trace.c/.h`, startup rotation in
  `front_android.c:host_start_common`, and bounded archive admission in
  `DiagnosticArchive.java:collect`. The archive recognizes a fixed
  28,704-byte file for each of four launches. A private file is initialized
  and mapped before producers can publish. Competing writer claims drop
  the new sample instead of waiting. The trace does not rely on a
  successful final export. A process exit and an OS/power failure have
  different durability guarantees.
- `present_enqueue` and its worker record source observation and CPU
  retirement. `present_one` records the successful submission before
  entering WSI, its result after return, and existing output-slot fence
  observations. `pace_poll` records compositor feedback. `vk_dq_drain`
  records entry to the timed condition wait with target and completed
  cursors. No new shared-queue or GPU wait. `crash_trace_report` checks
  layout, slot sequence, and incomplete records before reporting an event.
  The journal contains observed events, so skipped or overwritten evidence
  stays incomplete. A completion can be absent if a slot is not reused
  before the process dies.
- `cc -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -fsyntax-only nxnative/dm/android/crash_trace.c`
  passed. Focused crash trace tests 2/2 passed (SIGKILL, wrap, rotation,
  torn writes and bad headers), legacy trace 7/7 passed, existing
  `test_vk_present*.py` discovery 10/10 and `test_vk_dq_drain.py` 1/1
  passed. With scratch JDK 21.0.13.1, `test_standalone_diagnostics.py`
  passed 2/2 including archive scope and file-size limits.
  Full host retry with JDK and leak detection disabled is running.
  No new native APK or hardware data is claimed here.
- M0.3 remains in progress. Next record guest NVN pool/object lifetime
  and replay submit/completion independently, using observed generation
  or serialization identity where available. Keep high-frequency
  instrumentation bounded and avoid dereferencing pooled/recycled memory.
  Source enqueue intervals in the crash tail are still retention-limited.
  M0.4 device overhead measurement remains open.

## 2026-11-28 18:19 CST — M0.3 replay and NVN pool events

- Parent `2dd277c4d1a3fc61e3ca2a33fec16125218af3ff`. Actions 46205630358
  in progress at inspection. Resulting SHA is the Git commit containing
  this entry. The Vulkan capture begin/stop owner arms the tail for
  shared NVN calls. `gfx_vk_core.c` records final replay submissions and
  existing fence completions by the same serial and replay source ticket.
  GPU completion precedes CPU readback/retirement. Early replay groups
  share the final submission's completion fence.
- `hle_nvn.c:nvnMemoryPoolInitialize/nvnMemoryPoolFinalize` records
  initialization and logical finalization begin/end. Finalize entry does
  not dereference the object before the existing drain. Pool identity is
  its address, scoped to one process, and can repeat across lifetimes.
  Physical backing destruction remains distinct and is tracked in M4.
- Host focused `test_runtime_crash_trace.py` 2/2, `test_vk_capture_session.py`
  1/1, `test_nvn_sync_lifetime.py` 1/1 and `git diff --check` passed
  via unittest discovery. Supplied archive replay still reports its
  original five log segments. Full host retry with JDK started but
  did not produce a test summary before its session disappeared.
  No pass is recorded for that run. Native integration, hardware
  process death and overhead are pending.
- M0.3 implemented with validation pending. M0.4 needs a same-build,
  matched device trace with capture Off/Performance/Detailed. Source
  audit can continue through M1.2 and M2 while this hardware gate is open.
  Before M1.2, document the missing guest executable and register
  evidence in M1.1. The crash log includes PC/LR, registers and guest
  and host thread lists, but no instruction words at the fault site
  and no direct guest-handle mapping for host TID 0x4dd3.

## 2026-11-28 18:21 CST — M1 source-side findings and missing guest inputs

- Parent `92a75894be520d9d8b786d17e73bd88edd3f27f9`. Actions 46205811369
  pending. M0.1 46204926562 and M0.2 46205167060 completed successfully.
  No exact Phase II installed-build identity or device result yet.
- The archived crash contains x0–x28 and a stack backtrace beginning at
  main+0x1485824, but no guest text at main+0x142a0e0 or caller LR
  main+0x14864b4. Multiple registers are zero (x3–x6, x11), so fault
  address 0x9c alone does not identify a base register or structure member.
  A workspace search for main.nso/main.bin/main.elf and main.fixups.tsv
  found none. Require the exact rewritten text and matching build ID or
  a verified disassembly excerpt, including the instruction at LR-4.
- `hle_thread.c:thr_bt` intentionally skips the current TID. The current
  fault summary prints only the host TID/name, so the omission of an RHI
  backtrace is circumstantial rather than a direct mapping. The existing
  `thr_cur_handle` reads the current thread's guest TSD. Use it through
  the existing crash hook pattern. An exact executable-text excerpt
  can be taken with the existing nonfaulting `vm_read_overwrite`
  primitive already used for stack/register reads.
- Source-side candidates under review. `nvnSyncWait` preserves its
  original token across async replay, and timed waits explicitly fail
  when the token is unmapped. `nvnQueueWaitSync` logs and returns success
  on an unresolved fence; no fault-adjacent use established. NVN window
  acquire waits for previous asynchronous present job and CPU retirement
  before publishing the earlier render fence. An absent window or lack
  of a present result is distinct from render completion. No change to
  these contracts until a deterministic contradiction is established.
- Next: add bounded exact guest PC/caller words and guest TID mapping
  to `crash.c` without any new signal-handler locks. Preserve M1.1
  historical blocker. Continue M2.1 after confirming the effect of the
  global replay cursor in `present_one` and timing it in isolation.

## 2026-11-28 18:22 CST — M1 crash context and full host result

- Parent `92a75894be520d9d8b786d17e73bd88edd3f27f9`. This entry's
  introducing commit is the checkpoint SHA. Changed
  `crash.c:crash_guest_text/on_crash` and
  `hle_thread.c:svc_thread_main_init/crash_guest_thread_note`.
  Future Android crashes record up to eight mapped text words at each
  fault/call site, the module/build prefix and a direct guest-handle
  correlation when registered. Reads are bounded by text limits and
  use the existing fault-returning memory primitive. No new handler
  lock and no changes to crash recovery or guest execution.
- Added host extraction coverage for text start/end, nontext, unmapped,
  and misaligned PC. `test_runtime_crash_trace.py` passed 3/3 and
  `test_trace_runtime.py` passed 7/7. Same archive replay passed without
  inventing text or a guest handle. `git diff --check` passed.
- Full local host discovery on the `92a75894` checkout with scratch JDK
  and Python dependencies ran 935 tests in 65.537 s, 19 skipped, zero
  failures/errors. Command `PATH="$PWD/../phase2-jdk/bin:$PATH" ASAN_OPTIONS=detect_leaks=0 ../phase2-venv/bin/python -m unittest discover tests`.
  Leak detection, new crash excerpt's native Android path and target
  device remain unverified. This result covers the earlier crash tail
  and replay/pool additions.
- M1.1 for the historical crash remains blocked on the verified guest
  text; M1.2 remains open. The diagnostic addresses lack a direct
  mapping for the archived fault. M2.1 can proceed independently.
  `gfx_vk_present.c:present_one` currently invalidates an already
  signalled source/previous output fence if the global replay latest
  serial has advanced. `pace_desired` then charges a full recent scene
  and 3 ms for every affected output. Next isolate the cursor regression
  and use ticket-scoped replay serial/cost, preserving the half-vsync
  desired-time offset and existing Vulkan queue ordering.

## 2026-11-28 18:25 CST — M2.1 source-specific pacing estimate

- Parent `b88dc61e173eec288928caca5528e5defd730ddd`. Its exact Actions
  46206103735 is running. Resulting SHA is this journal entry's commit.
  `gfx_vk_replay_work.h` and `gfx_vk_core.c` preserve the actual final
  submit serial of a closed exact source. Added independent estimate input
  from the latest complete replay sample within four sources. Stale,
  mismatched or open slots cannot claim readiness.
- `gfx_vk_present.c:pace_dependencies_remaining` uses the matched replay
  dependency and existing zero-time observations of local source-chain and
  preceding-output fences. The deadline consumes estimated remaining
  work, with partial replay scaled by pending groups and clamped to two
  refresh intervals. Separate provisional quarter-refresh estimates cover
  pending post-replay and prior-output work. The own-blit 3 ms allowance
  and half-vsync desired-time offset are preserved. No later global cursor
  check can invalidate an already completed dependency. These estimates
  affect timing only. They do not authorize resource reuse and the
  proportional estimates need compositor and workload validation.
- Focused RED against `git show HEAD` extracts failed because global
  replay advancement invalidated the previously retired source. GREEN
  `python3 -m unittest discover -s tests -p test_vk_pace_dependencies.py -v`
  1/1, `test_vk_replay*.py` discovery 5/5, `test_vk_present_admission.py`
  1/1, whitespace check passed. Fixtures include delayed and unrelated
  serials, partial retire, unknown/clamped samples, 120 Hz and fractional
  40 FPS behavior. Android native and hardware results remain pending.
- M2.2 starts next. The actual baseline already avoids FG dispatch if
  its optional deadline has passed. It does not reserve measured execution
  cost before that deadline. Inspect `dm_fg_frame` around its existing
  optional admission, and test `dm_present_real_period` under late,
  rejected optional prefixes without changing fixed-mode selection.

## 2026-11-28 18:28 CST — M2.2 predictive FG admission and real deadline

- Parent `40608f39daa9e02ad414bf62d726efa9e6079970`. Resulting SHA
  is this entry's Git commit. M2.1 Actions 46206316463 failed its host
  regression step with `ValueError: substring not found` in
  `test_resolution_present_path.py` (fixture used the old scheduler
  argument). Software Vulkan passed and APK was skipped. Updated the
  fixture to retain the queue-lock and submit-order assertions against
  the new timing computation. Resolution suite now passed 72/72 locally.
- `dm_fg_frame` uses a recent stable matching timing sample (epoch,
  scale, extent, generated count, last eight serials) to reject work
  predicted to miss its optional deadline before recording. Unknown
  cost retains the existing expiration check. Suppression preserves
  configured Fixed/Adaptive mode and pending graph ownership.
  `dm_present_recovery_period` reserves only one hold for the real
  output after a rejected optional suffix and expired deadline.
  A healthy batch retains the original full source interval.
- RED `test_vk_present_admission.py` failed on the missing deadline
  helpers. First FG suite run had 24 passes/1 fixture failure
  `expired optional batch reached recording` because its extraction
  skipped the renamed guard. Added matching timing fields and
  predictive/stale cases. First output fixture compile lacked its
  `mono_ns` fake. With both fixed: presentation discovery 10/10,
  FG discovery 25/25, `test_vk_output_present.py` 1/1,
  resolution discovery 72/72, pacing 1/1 and `git diff --check` passed.
  Existing cadence model covers 60→40→60 but the integrated WSI/device
  workload, asynchronous ordering and combined signed APK are pending.
- Next M3.1/M3.2: `fg_timing_read` drops configuration-epoch changes
  and records no query envelope for a dual-graph seed. The source
  ledger only binds full accepted generated batches, so genuine work
  disappears when WSI rejects a generated suffix. Use the existing
  serial-correlated source budget to retain submitted work independently
  of acceptance. Keep stage spans separate from exclusive GPU time.
  M2.3 wait attribution remains open and its recorder repair is retained.

## 2026-11-28 18:31 CST — M3.1/M3.2 separate FG execution from WSI result

- Parent `e8f6582614ea70468bf24fa21aca108de1e9b97d`. Its Actions
  46206539359 is running. Initial crash-tail Actions 46205630358 and
  replay/pool Actions 46205811369 succeeded. The latter corresponds to
  92a75894, which also passed local host discovery with 19 skips.
- `dm_framegen.c:fg_timing_read/dm_fg_frame` adds two timestamps
  around the full FG submission, including cold init, pending graph
  seed and transition work. Reads reuse a retired slot and never
  wait for query results. Previous graph epochs can contribute exact
  completed execution to their own serial. Stable interpolation
  stages retain the existing generation and timing epoch checks.
- `gfx_vk_source_budget.h` now tracks work independently of WSI
  acceptance, including a serial with zero generated frames. A known
  no-submit case records zero; a submitted frame without queries is
  unknown. `present_window` joins by exact serial, scale, dimensions and
  generated count. Replay-integrated GSR 2 remains inside the replay
  sum. Entire spans are conservative workload estimates and may
  overlap. Geometry/lifecycle resets still discard stale rows. Slots
  whose queries are destroyed before collection remain unknown.
- Focused `test_vk_fg_timing.py`, `test_vk_adpf_gpu_join.py`,
  `test_vk_source_budget.py`, `test_vk_guest_flow_cost.py` and
  `test_vk_output_present.py` each passed 1/1. FG discovery passed
  25/25. Tests include seed-only cost, out-of-order serials, wrong
  generation counts, and total-query wrap. `git diff --check` passed.
  Combined full host/native CI and device costs remain pending.
- M3.3 remains open. Separate governor eligibility for display/graph
  convergence from executed cost, attribute actual displayed outcomes
  when available and check resets against fresh execution evidence.
  Continue M5.1 independently: audit `perf_android.c:hint_threads_scan`
  and `adpf_submit_source` for actual participant CPU, which is already
  measured for producer/replay and currently used only as a lower bound.

## 2026-11-28 18:32 CST — M5.1 ADPF attribution inspection

- Parent `3552e0c5b362f62160a6dfc9fddbb411004a92d7` verified clean after
  publication. M3.3 remains open. M5.1 proceeds independently with existing
  producer/replay CPU measurements and the executed FG ledger integration.
- `perf_android.c:hint_report_source` uses elapsed wall minus present
  queue residency as a CPU estimate. `hint_source_drain` also marks
  CPU overload on wall minus intentional pacing. In the regression
  archive this assigned almost 100% of a stalled frame to CPU when
  GPU timing was unavailable. Confirmed arithmetic and source eligibility
  are independent of any proposed fix in the guest scheduler.
- `hint_threads_scan` may add up to five Android threads, but only the
  acquire producer and replay owner expose source-attributed thread CPU.
  Their intervals can overlap or refer to the same TID. Use the largest
  measured participant interval as a lower bound, report complete CPU
  only for a measured single-participant session, and avoid treating waits
  or unknown CPU as overload. Other participants require future direct
  measurements. Preserve the legacy GL path and accepted target updates.
- `adpf_publish_recent` retries up to eight source tickets but the
  hint consumer expires at four, potentially discarding valid
  asynchronous timing. Match the publisher's horizon with bounded
  queue storage and retain same-epoch, same-target correlation.
  Next test missing GPU, nonparticipating/multiple TIDs, delayed samples,
  and target and epoch transitions in `test_vk_adpf_source_reports.py`.

## 2026-11-28 18:34 CST — M5.1/M5.2 measured ADPF workload

- Parent `3552e0c5b362f62160a6dfc9fddbb411004a92d7`. Its Actions
  46206740718 is running. Fault-context Actions 46206103735 succeeded.
  Resulting SHA is this entry's commit.
- `hint_report_source` selects measured acquire/replay CPU only from
  actual hint participants; overlapping intervals use the maximum.
  Unmeasured sessions skip CPU-only reporting, partial coverage uses
  the observed duration lower bound, and a structured report requires
  one fully observed participant and exact source GPU timing. CPU
  and GPU overload streaks are independent. Wall time/pacing no longer
  signal a CPU increase on this NVN path. Legacy GL fallback, rate
  adaptation and accepted-target handling are preserved.
- `gfx_vk_adpf_source.h` pairs an eight-ticket expiry with 12 bounded
  pending slots, matching the existing publisher's lookback. Changed
  lifecycle, accepted target and participant revision invalidate waiting
  reports. `trace_runtime.py` separates measured CPU from the older
  wall-based estimate.
- `test_vk_adpf*.py` discovery passed 3/3, `test_game_mode.py` 4/4,
  trace analyzer 7/7, and whitespace check passed. Tests cover unknown
  and incomplete participants, deliberate waiting separated from CPU,
  exactly delayed GPU timing, report ordering, target and epoch
  transitions. Full local host test retry running on current worktree.
  Long-run device behavior, extra worker attribution and overhead
  remain pending.
- Next M4.1: the historical 90/91 pool window occurs after the older
  run set the reuse budget to zero at 846 MB system available. The
  crash run also reduced the pool cache to zero at 830 MB, but its
  largest retained destruction window is 203.2 ms. Keep the pressure
  limit. Inspect `pool_copy_back`, `pool_back`, `zcf_take/zcf_put`
  and existing slab compatibility to split mapping, blocking locks,
  cache admission, and driver retirement.

## 2026-11-28 18:37 CST — M4.1/M4.2 bounded pool-retention eviction

- Parent `d31e6d92502aab10ca6e186531bf4d699126e34c`. Resulting SHA
  is this entry's commit. Full host run at the ADPF worktree ran 936
  tests in 65.939 s, 19 skips and no failures/errors, with scratch JDK
  and leak detection disabled. Native CI/device gates remain separate.
- Confirmed the largest historical zero-reuse window occurs after
  the pressure monitor disabled retention. The current slab limit is
  256 KiB and the aggregate historical window averages 1.65 MiB per
  pool. Aggregate bytes cannot establish every pool's eligibility,
  memory type or alignment. Existing `mtl_pool_del` already sends
  non-retained Vulkan buffers to the retirement worker; guest
  copy/remap still happens synchronously to preserve alias visibility.
- `zcf_put` no longer destroys multiple idle retained buffers to admit
  one new entry. It selects at most one completed victim large enough
  to make room, or leaves the new backing to the existing deferred
  path. Pressure budget publication is serialized with insertion.
  No budget, compatible reuse class or retirement fence was widened.
  Added capture-only table/lock and guest remap timing to pool windows.
- RED `test_vk_pool_reuse_eviction.py` against the existing path aborted
  on its multiple-victim assertion. GREEN `test_vk_pool*.py` passed 2/2,
  `test_resolution_pool*.py` passed 2/2, trace analyzer 7/7, whitespace
  check passed. Cached-pool tests were skipped 3/3 for missing NDK
  headers. Native CI and physical 8 GB acceptance remain outstanding.
- M4.3 needs matched per-pool evidence on the full device workload
  before expanding any class. Next M6.1/M6.2: diagnose recovery vetoes
  in `dm_fg_shadow_present` and `fg_upward_poll`. A preflight worker
  that fails to start currently consumes the shared 12-second lease.
  Keep active-graph limits and cold rollback while making admission
  transaction-aware. M7 fair recovery remains independent.

## 2026-11-28 18:39 CST — M6.1/M6.2 transaction-aware flow recovery

- Parent `15292d038a0f9a46d19e2cc6b71369a72cb4eb19`. Its pressure/pool
  Actions 46207206456 is running. Exact M3 execution ledger Actions
  46206740718 succeeded. Resulting SHA is this entry's commit.
- Confirmed `dm_fg_shadow_present` previously spent a 12-second timed
  lease before launching a preflight worker. A refused/failed launch
  and an infrastructure veto shared one report status. Missing or
  rejected present results could also cancel active graph preparation.
  Positive residual isn't necessarily surplus: the governor intentionally
  requests a lower scale at 90% utilization of the remaining FG budget,
  sustained with a worthwhile predicted improvement. Log this separately
  from exhausted residual and acceptance pressure.
- The present owner claims a tentative busy transaction before upward
  preflight. A launch failure releases it promptly. Warm/cold admission
  keeps the live graph exclusion but starts the timed quiet interval
  only on upward publication. Safety reductions retain their hold.
  Config/geometry changes can still cancel an incompatible request.
  A rejected WSI output or source with no FG submission no longer by
  itself cancels an in-flight request. The existing exact per-heap
  reservation and post-retirement cold replacement/restore policy remain.
- RED `test_vk_fg_quality_recovery.py` failed to compile without the
  tentative-claim API. First extraction run had three fixtures needing
  the moved hold or new ownership field. Refreshed the fixtures without
  removing graph-reservation/rollback assertions. GREEN FG discovery
  25/25, resolution FG discovery 3/3, whitespace check passed.
  Autonomous hardware 50→25→50% recovery, all veto reasons and fairness
  across the two temporal owners remain pending.
- Next M7.1: use full executed FG cost for reconstruction headroom even
  if WSI rejects output. Replace the existing 40%-cadence measured
  ceiling only when fully measured same-workload display/replay/FG
  evidence supports a larger residual. Keep safety margin and nominal
  fallback for incomplete observations. Verify both reconstruction
  owners and recovery behavior using the existing host policies.

## 2026-11-28 18:41 CST — M7.1 presentation temporal cost join

- Parent `de0013dec773066ebefe8a918f74f0300e18b9fd`. Resulting SHA is this
  entry's commit. `present_window` now joins the executed FG envelope
  into GSR 2 headroom even when WSI rejects the generated suffix.
  Stable matching graph/extent and a real present are still required
  for prospective headroom. The source execution ledger records costs
  independently. The integrated GSR 2 owner already receives measured
  execution through that ledger.
- Retained nominal 20% initialization and the existing measured
  40% safety cap for this checkpoint. A WSI-incomplete batch can have
  valid execution evidence but not a complete estimate of future
  presentation work. Do not raise the cap from the historical 8.753 ms
  observation alone. Remaining work is candidate headroom above 40%
  with measured mandatory costs, fair same-workload probes, and the
  handheld/docked image and output matrix.
- `test_vk_output_present.py` 1/1 passed, including an executed
  three-output FG batch with zero accepted generated outputs and a
  valid reconstruction cost row. `test_vk_recon_headroom.py` 1/1,
  `test_vk_flow*.py` discovery 4/4 and `git diff --check` passed.
- M8.1 next: replay the recorded 600-source windows into repeatable
  descriptor/pipeline/submit/GPU measurements. The crash tail has
  33 windows (median replay 5.39 ms, descriptors 1.92 ms, pipeline keys
  0.26 ms, submit 0.61 ms, GPU 10.45 ms). It reports 14 on-demand
  graphics builds at 4.83 ms total across those windows, with zero in
  28 windows. Late windows are mostly descriptor/replay/GPU work.
  Separate outstanding prewarm work and current admission rejection
  reasons before changing thresholds or barriers.

## 2026-11-28 18:43 CST — M8.1 reproducible replay and prewarm observations

- Parent `be712e421d1bdf2949cfe35bfa676a17cc9fb3b6`. M7.1 Actions
  46207589409 and M6.1/M6.2 Actions 46207429901 were running.
  M2.2 Actions 46206539359 and M3 Actions 46206740718 succeeded.
  Resulting SHA is the commit introducing this entry.
- `gfx_vk_prewarm_admission.h:vk_prewarm_try` counts admits,
  overlapping speculative work, demand/post-demand hold, insufficient
  quiet observations, and stale sources. `vk_pipeline_prewarm_source`
  reports nonempty windows every 600 real sources. Admission semantics,
  12-source threshold, 500 ms demand exclusion, cache keys and the
  immutable descriptor cache remain unchanged. Counters are attempts,
  not unique cache misses. Existing logging already records demand
  compile, pipeline keys, descriptors, queue submit and GPU rollups.
- `trace_runtime.py` now reports those retained rollups and future
  prewarm windows per log. Confirmed 33 replay windows, 14 on-demand
  graphics builds (4.83 ms total) and zero such builds in 28 windows in
  the crash tail. Startup prewarm made 500 of 674 graphics records and
  80 of 95 observed compute variants. The sampled windows show more
  replay/descriptor and GPU work later, with limited evidence that
  demand compilation is the sustained bottleneck.
- `test_vk_prewarm_admission.py` 1/1 and `test_trace_runtime.py` 7/7 passed,
  including counters and reset, delayed demand, lifecycle and parser
  coverage. Original archive replay and whitespace check passed.
  No Vulkan barrier or speculative compilation threshold changed.
- M8.2 remains open pending matched live hot-path measurements by reason;
  current capture has neither exact crash runtime identity nor live
  admission counter coverage. M9.1 next: run exact-head suite and a
  combined deterministic source/pacing/acceptance/cost regression.
  Verify Android APK receipt and signer in the exact Actions run.

## 2026-11-28 18:45 CST — M9.1 integrated host trace and M9.2 build receipt

- Parent `c3465a1349536cc40e3d0399bca84c6448fa7c31`. Its Actions
  46207758920 is running. M5 ADPF Actions 46206974661 succeeded.
  Resulting SHA is this entry's commit.
- Added `tests/test_vk_source_pipeline_trace.py` to combine actual PACER,
  optional admission, deadline recovery, replay dependency and execution
  ledger helpers on one deterministic 720-source clock. Injected 60→40→60
  source cadence, a refresh change, WSI deadline rejection after
  generation submission, and matched whole-stage timing. The test
  asserts bounded planned output, autonomous recovery, preserved real
  cadence and retained executed cost after rejection. This uses a
  synthetic service and compositor model.
- Updated the existing Android workflow to require the source commit
  in the native smoke ELF and the builder's packaged runtime source
  stamp. It prints the smoke ELF build ID, verifies the existing
  expected signer and prints the APK SHA-256. Builder identity and
  the separately built installed game runtime's ELF identity remain
  distinct. No tag/release publication.
- Focused integrated test 1/1, payload stamp tests 2/2, workflow YAML
  parse, `bash -n` for both changed steps, and whitespace check passed.
  Full local host suite current build is running alongside Actions.
  Required independent SPIR-V/software Vulkan checks are in Actions
  because the local environment has no SPIR-V validator or Vulkan ICD.
- Before baseline from the original crash member: accepted real output
  to compositor display p50/p95/p99 24.49/40.68/49.12 ms across 18,051
  records, resync 7.76%, replay-window averages p50 5.39 ms, descriptor
  p50 1.92 ms and GPU p50 10.45 ms. Logged long-frame samples are
  selected and cannot supply full-session source cadence. No matched
  hardware after capture, post-change crash outcome or p50/p95/p99
  source throughput comparison is available.
- Next: inspect exact-head workflow jobs, signer, runtime source stamp,
  native smoke ELF build ID and artifact receipt. If green, perform
  physical M9.3 against the documented regression and matched device
  matrix. Hardware-only gates and historical guest symbolization
  remain open. Continue to retain specific unfinished subtask actions.

## 2026-11-28 18:49 CST — M1.2 confirmed asynchronous present ownership race

- Verified parent `ed67b6be7320f93966dcc522cc223a217183fd26`. Exact
  Actions 46207972761 passed host/SPIR-V and software Vulkan, APK still
  running. Full local discovery on the exact checkout: 938 run, 19
  skips, zero errors/failures. Address/UB sanitizer runs of the
  integrated trace, crash-tail and eviction fixtures passed 5/5 with
  leak detection disabled. The exact crash-to-object attribution
  remains blocked.
- `hle_nvn.c:nvnQueuePresentTexture` publishes a guessed
  `ASYNC_FENCE | (g_job_enq + 1)` before acquiring `g_job_mu`.
  A different producer can enqueue between the guess and the
  actual enqueue, advancing the assigned ID. Window acquire can
  therefore wait for the wrong replay job and then pass the unresolved
  tagged value to the untagged presentation-retirement wait. Queue
  fence snapshots also mix atomic and plain accesses to the enqueue
  cursor. This source-level defect is independent of a claim that it
  caused the captured FFR SIGSEGV.
- Next: publish the assigned present ID from `job_push` under the
  owning mutex and atomically publish/load the enqueue cursor. Preserve
  the existing multi-waiter and software/GPU retirement separation.
  Test two producers and stale final publication with source-extracted
  concurrency fixtures. Run the exact signed workflow again after fix.

## 2026-11-28 18:51 CST — exact asynchronous window present publication

- Parent `ed67b6be7320f93966dcc522cc223a217183fd26`. Resulting SHA is
  this entry's commit. `job_push` owns both the assigned sequence and
  the window's pending job tag. The enqueue cursor is atomic and
  published after the queue entry and tag. `job_present_complete`
  replaces only its own pending tag, preserving a later publication.
  Acquire resolves tagged replay jobs before waiting for an untagged
  software presentation ticket. Synchronous publication now matches
  the existing acquire memory ordering. No GPU wait was added.
- RED `test_nvn_present_job_ticket.py` failed on
  `load(ticket) == ASYNC_FENCE | first`: a competing submit advanced
  the sequence between prediction and enqueue. GREEN NVN tests
  10/10, existing presentation-retirement test 1/1. The new race
  harness also passed with address and undefined-behavior sanitizers
  (leak detection disabled). It verifies both the exact ID and
  preservation of a newer pending tag during old completion.
  `git diff --check` passed.
- This closes a source-proven ownership defect. The old FFR instruction
  and thread mapping remain unresolved. Hardware crash acceptance
  and exact signed APK for this code require a new Actions run and
  device capture. Next verify the new branch SHA, host suite, artifact
  identity, and record the final validation checkpoint.
