# Phase II resumption handoff

Branch `fix/ffr-performance-audit-20261128`. Baseline remote HEAD
`73db68d03734695772afefeba0d6b470be1df7c0`, audited runtime
`d08eb6ef5152d1f1f031ad2469d2c6555061b142`. Roadmap checkpoint
`6b83ab247d7f3bbb55d07c8405ea14af3ab7d08d`. M0.1 checkpoint is `fb3edbd2556d81532b7050e4f6bcb316302cbd02`.
Architecture correction is `af9d6372c34d5c9e61c7ccbaebe7ca2227134c04`.
Latest expected checkpoint is the commit introducing this handoff update. Fetch and inspect branch,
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

**Active M0.3** — the current checkpoint adds a fixed-size crash tail
with source/WSI/GPU-output and recorder-wait events. Verify
`python3 -m unittest discover -s tests -p test_runtime_crash_trace.py -v`.
Next locate the matching replay fence/cursor at `gfx_vk_exec.c` and
logical NVN lifetime owners in `hle_nvn.c` and `gfx_vk_core.c`.
Extend timestamps/identities while preserving the bounded recorder. Do
not defer the whole M1.2 source-side investigation for missing guest
disassembly.

**Validation** — reference Actions 46200328626 jobs succeeded. Artifact
contents and installed runtime identity unverified. Phase II exact-head CI
and hardware gates open. Actions 46204926562 and 46205167060 correspond
to M0.1 and M0.2. Local full suite with JDK 21 is in progress at
`../phase2-crash-tail-full-host.log`. Leak detection remains outstanding.
