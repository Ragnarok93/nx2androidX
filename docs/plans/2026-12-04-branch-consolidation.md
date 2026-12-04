# Android branch consolidation — 2026-12-04

Owner requested audit, merge to android, and retire remaining branch refs. The integration tree remains authoritative; older implementations are not restored over newer fixes. Divergent tips are additional parents of the consolidation commit to preserve all history.

| Audited branch | Tip | Disposition |
|---|---|---|
| `android` | `ff1f3e03fe3d9b14a8ebdf077c2a7ff4e92907c6` | Pinned signer already integrated |
| `checkpoint/spatial-upscaling-20261124` | `4429375bb72eba4f035f8f20e30046862029f0f2` | Ancestor |
| `ci/gsr2-android-apk-20261124` | `88cf9a9de4542069a3765a73b6712692ab4dd5ba` | Signing and CI superseded |
| `ci/inspect-android-build-20261118` | `5276f0891a4813c4681fe6cb18a8aad20feb78cd` | Absolute apksigner path and signing verification already integrated |
| `feature/removable-sd-apk-export-20261118` | `f887971465f83bc2e8ccb7e783059677fefd5fda` | SD selection and service validation restored; compression changes already present; split-export and new UI preserved |
| `feature/universal-gsr2-20261124` | `ee1a0961c8d10fa0abad2cd13cce703af7ac0bc3` | Ancestor |
| `feature/upstream-recompiler-profile-sync-20261128` | `cca12bcde1404c559fccc7aa73426cf83e1f315d` | Ancestor |
| `fix/android-app-stability-20261203` | `b46b892de82df195effc063f4ddc4fb5aaa9d09f` | Ancestor |
| `fix/android-port-memory-pressure` | `8135c70ac00d17b7211040187d51faa5d20d1204` | Ancestor |
| `fix/android-split-export-storage-20261128` | `14e5c262809d07c016917e5305e5a14fb5b19268` | Ancestor |
| `fix/bounded-shader-storage-20261129` | `7ca2bfb6a06b7ecb1dfdf06e8f6b4c37c7ebd84c` | Ancestor |
| `fix/ffr-performance-audit-20261128` | `2f95dd64c3acc669e203267d073a2da938b2222c` | Ancestor |
| `fix/ffrs-upstream-niagara-vulkan-20261121` | `d65e6052e8b51e9c82b230362319a18d677b31e4` | Ancestor |
| `fix/ffrs-xclipse-render-stage-capture-20261119` | `10dcbcebc966ac51ebfefe1738537e0498a99740` | Ancestor |
| `fix/shader-throughput-20261129` | `2f95dd64c3acc669e203267d073a2da938b2222c` | Ancestor |
| `fix/sparking-zero-inline-iostore-20261128` | `1e700566f675636767d65e765ff7099666a7bb24` | Ancestor |
| `test/ffr-pipeline-cache-recovery-20261129` | `912ba2880af44279d6b153dcc0386056818106df` | Runtime, comparator and tests byte-identical; checkpoint superseded |

Removable export backport: `1baec53f20337e4ead5e49780b490d13f0411d64`. Restored SD selection, configuration persistence, service revalidation, CLI destination forwarding, JVM tests, and architecture gate. The old branch-only exporter workflow is redundant with the full test suite. Also retain the scan-test completion ordering fix and reuse the current localized external-volume label.

The one-shot consolidation job runs only after all Android APK, host, Vulkan and builder JVM gates succeed on the exact consolidation commit. It checks every remote ref against the audited manifest and every tip for ancestry; an atomic lease-guarded push updates android and deletes only the audited refs. Any conflict or protection refusal leaves refs unchanged. No release tag or gameplay acceptance claim is made.

## Build #916 gate reconciliation

The signed APK, native link, host regression and Vulkan checks completed successfully. The newly restored `checkArchitectureBoundaries` task rejected nine unlisted, pre-existing feature-to-data imports. All nine were confirmed in pre-consolidation commit `d364bffac3141c5475494be0f4481dc434ab2099`. Register those exact file/import pairs as legacy migration debt; retain the domain, new-import and stale-allowlist assertions unchanged. The one-shot consolidation guard is re-armed for the corrected push. No branch ref was changed by the failed cleanup gate.

## Build #917 gate reconciliation

The architecture task now reported six stale allowlist entries after the new-import assertion passed. Audited all 11 distinct feature paths in the existing allowlist against the exact failed commit: BuildsScreen has no feature-to-data imports and GameDetailScreen was removed; the remaining 13 pairs match the source exactly. Remove only those six obsolete entries, retain every architecture assertion, and run builder JVM/architecture checks immediately after SDK setup instead of after signed APK generation to fail early. Re-arm the one-shot guarded consolidation for this transition.
