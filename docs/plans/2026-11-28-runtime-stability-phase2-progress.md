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
