# Phase II resumption handoff

Branch `fix/ffr-performance-audit-20261128`. Baseline remote HEAD
`73db68d03734695772afefeba0d6b470be1df7c0`, audited runtime
`d08eb6ef5152d1f1f031ad2469d2c6555061b142`. Roadmap checkpoint
`6b83ab247d7f3bbb55d07c8405ea14af3ab7d08d`. Latest expected checkpoint
is the commit introducing this handoff update. Fetch and inspect branch,
worktree and Actions before resuming with the roadmap and journal.

**Complete M0.1** — focused host tests 7/7, original ZIP replay passed.
Archive `nx2android-render-diagnostics-20261128-174212.zip` SHA-256
`781628475c512b7fac29ba9f210c0814fa153f96cd5e1fd09a20730dbcd2bc2b`.
Run `python3 devtools/trace_runtime.py ../evidence/nx2android-render-diagnostics-20261128-174212.zip`.
Do not combine historical stall/pool samples with the crashed member.
Crash symbolization still needs matching FFR 1.0.1 guest main or verified
same-build disassembly and module identity. The source ownership audit
can proceed independently.

**Active M0.2** — start with `front_android.c:host_start_common`,
`loader.c`, `gfx_vk_capture_session.inc`, `gfx_vk_core.c`, and
`DiagnosticArchive.java`. Reuse the runtime ELF note helper and existing
source of full build Git SHA. Identify the first valid guest main and
shader metadata boundary, then cover startup/archives. Run
`python3 -m unittest discover -s tests -p test_vk_runtime_identity.py -v`
and `python3 -m unittest discover -s tests -p test_standalone_diagnostics.py -v`.

**Validation** — reference Actions 46200328626 jobs succeeded. Artifact
contents and installed runtime identity unverified. Phase II exact-head CI
and hardware gates open. Local full host retry with scratch dependencies
and leak detection disabled is pending at `../phase2-host-tests.log`.
