# Phase II resumption handoff

Branch `fix/ffr-performance-audit-20261128`. Baseline remote HEAD
`73db68d03734695772afefeba0d6b470be1df7c0`, audited runtime
`d08eb6ef5152d1f1f031ad2469d2c6555061b142`. Roadmap checkpoint
`6b83ab247d7f3bbb55d07c8405ea14af3ab7d08d`. M0.1 checkpoint is `fb3edbd2556d81532b7050e4f6bcb316302cbd02`.
Architecture correction is `af9d6372c34d5c9e61c7ccbaebe7ca2227134c04`.
M0.3 replay/pool checkpoint is `92a75894be520d9d8b786d17e73bd88edd3f27f9`. Latest expected checkpoint is the commit introducing this handoff update. Fetch and inspect branch,
worktree and Actions before resuming with the roadmap and journal.

**Complete M0.1** — focused host tests 7/7, original ZIP replay passed.
Archive `nx2android-render-diagnostics-20261128-174212.zip` SHA-256
`781628475c512b7fac29ba9f210c0814fa153f96cd5e1fd09a20730dbcd2bc2b`.
Run `python3 devtools/trace_runtime.py ../evidence/nx2android-render-diagnostics-20261128-174212.zip`.
Do not combine historical stall/pool samples with the crashed member.
Crash symbolization still needs matching FFR 1.0.1 guest main or verified
same-build disassembly and module identity. The source ownership audit
can proceed independently.

**M0.2 implemented, validation pending** — startup runtime Git/ELF,
guest-main NSO ID prefix and accepted DMSV version in the normal log.
The analyzer exposes same-run startup identity without merging events.
Check CI at the startup-identity commit and verify a new signed runtime's
startup identity against its mapped ELF. The original archive cannot
retroactively identify the crashed binary.

**M0.3 implemented, validation pending** — bounded tail contains source,
WSI, replay submit/completion, recorder waits and logical NVN pool lifetimes.
Verify with `python3 -m unittest discover -s tests -p test_runtime_crash_trace.py -v`.
M0.4 needs controlled Android hardware measurements at Off, Performance
and Detailed capture levels.

**M1.1 blocked, M1.2 active** — the crash tail provides registers, backtrace
and host/guest thread lists, but no fault instruction bytes or confirmed TID
mapping. Obtain the exact relocated/recompiled FFR 1.0.1 main text at guest
module offsets `0x142a0e0` and `0x14864b4` with its build ID and map.
Future Android logs now contain bounded PC/LR-4 words and a direct guest
thread handle when available. Continue auditing `hle_nvn.c`, replay owners, `gfx_vk_core.c` queue/retirement, and
`gfx_vk_present.c` acquire/release. Run the NVN sync/descriptor/present
regressions and map concrete defects to the recorded fault evidence.

**M2.1 implemented, validation pending** — the output estimate uses the
source's exact replay serial and local fences. Test
`python3 -m unittest discover -s tests -p test_vk_pace_dependencies.py -v`.

**M2.2 implemented, validation pending** — predictive before-recording
FG admission uses same-batch timing. An expired optional suffix no longer
adds skipped slots to the real output deadline. Run focused present/FG
discovery and resolution validation, then an integrated WSI stress trace.

**Active M3.1** — inspect `dm_framegen.c:fg_timing_read/dm_fg_frame` and
`gfx_vk_source_budget.h:dm_source_budget_track_fg/dm_source_budget_fg_complete`.
Track completed execution by serial and source across seed, transition and
rejected WSI cases. Preserve stable-only results for quality policy where
needed. Extend `test_vk_fg_timing.py`, `test_vk_source_budget.py` and
`test_vk_adpf_gpu_join.py`.

**Validation** — reference Actions 46200328626 jobs succeeded. Artifact
contents and installed runtime identity unverified. Phase II exact-head CI
and hardware gates open. Actions 46204926562 and 46205167060 correspond
to M0.1 and M0.2. Actions 46205630358 covers the initial crash tail. Local full
suite on 92a75894 ran 935 cases, with 19 skipped and zero failures. Leak
detection was disabled. M2.1 Actions 46206316463 failed its host fixture;
the corrective checkpoint passes the resolution suite locally.
