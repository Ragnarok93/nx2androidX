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
