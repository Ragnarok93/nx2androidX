# Phase II resumption handoff

Branch `fix/ffr-performance-audit-20261128`. Baseline remote HEAD
`73db68d03734695772afefeba0d6b470be1df7c0`, audited runtime
`d08eb6ef5152d1f1f031ad2469d2c6555061b142`. Roadmap checkpoint
`6b83ab247d7f3bbb55d07c8405ea14af3ab7d08d`. M0.1 checkpoint is `fb3edbd2556d81532b7050e4f6bcb316302cbd02`.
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

**Active M0.3** — inspect `gfx_vk_dq.c` drain wait boundaries,
`gfx_vk_present.c` source/output transitions and `DiagnosticArchive.java`
rotation. Extend bounded capture with asynchronous crash-resilient
snapshots, a versioned format and deterministic torn/wrap tests. Preserve
independent submit/complete/accept/display/retire markers.

**Validation** — reference Actions 46200328626 jobs succeeded. Artifact
contents and installed runtime identity unverified. Phase II exact-head CI
and hardware gates open. Actions 46204926562 in progress. Local full retry
ran 933 tests with 20 skips and four missing-`javac` errors. Leak detection
was disabled for that retry and remains outstanding.
