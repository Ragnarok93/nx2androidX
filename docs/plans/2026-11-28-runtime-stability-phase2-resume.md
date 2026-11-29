# Phase II resumption handoff

Branch `fix/ffr-performance-audit-20261128`. Initial remote HEAD
`73db68d03734695772afefeba0d6b470be1df7c0`; audited runtime parent
`d08eb6ef5152d1f1f031ad2469d2c6555061b142`. The phase starts at the
commit that introduced this handoff. Verify remote and local refs, working
state, changed files and Actions before resuming. Read the roadmap and journal.

**Active M0.1** — baseline analyzer only handles `scaling_frames.tsv`.
Run `python3 devtools/trace_runtime.py ../evidence/nx2android-render-diagnostics-20261128-174212.zip`
from the checkout. Inspect the existing log formats before implementing
a bounded per-session logs-only report and fixtures in
`tests/test_trace_runtime.py`. Preserve existing TSV output. Retrieve the
same named archive if the workspace disappears and verify SHA-256
`781628475c512b7fac29ba9f210c0814fa153f96cd5e1fd09a20730dbcd2bc2b`.
Baseline suite command `python3 -m unittest discover tests` ran 706 cases and failed in this environment. See the journal for dependency
and LeakSanitizer errors. No runtime changes in the roadmap checkpoint.

**Validation** — reference Actions 46200328626 jobs succeeded. Signed
artifact contents and installed runtime identity remain unverified. All
Phase II host/native/hardware gates are open. There is no connected gameplay
evidence for a post-change build yet. Exact crash instruction analysis
requires the matching FFR 1.0.1 guest main and module identity or a verified
same-build disassembly/register excerpt. Source ownership audit can proceed
independently after M0.1.

Keep all earlier commits and Phase I progress. Repeat the three-document
checkpoint before beginning M0.2 and at the triggers in the roadmap.
