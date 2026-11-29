# Upstream recompiler and profile synchronization — integration branch

Starting point: a3b8802984151d49f2a2115b8caf6733d2cdf1c2 (performance branch, CI repair).
Direct upstream: zFitness/nx2androidX 7e1ea3efa76508c88753325e7e05065c81f8578b.
Engine references: seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1; shirai91/nx2android f451c146b3688ee389aed5e9e0f7d5e87e69366d; igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc.

## Constraints
**Scope correction (2026-11-29):** Export-only product. Preserve runtime improvements inside generated game APKs; do not develop the builder's in-app player. Stop collection Binder/service/sender expansion until core upstream backports and profile reconciliation are finished. Collection extraction, payload sealing and provenance remain useful; future collection execution must be owned by an exported APK, not the builder. Prioritize recompiler/SPIR-V, compatible archive readers, engine dependencies, strict DLC and profile reconciliation. Treat non-Switch1 IDs and Apple-only assets as review/exclusion candidates, not mandatory imports.

Keep the Android Vulkan runtime, reconstruction, LSFG, diagnostics and local profile overrides intact. Do not advertise imported profiles as verified on this fork. Preserve upstream authorship, profile notes and exact Git trees. Integrate on a dedicated candidate branch until tests pass; no release or merge into the performance branch without a passing gate.

## Checklist
- [x] Repair the malformed reader splice; commit on the performance branch (a3b8802).
- [x] M0: Repaired performance branch ff5f69e passed run 46227730737; integration 3429a7c passed run 46229671456.
- [ ] M1: Reconcile CNMT program selection, DLC extraction, content version handling, and archive-specific diagnostics; exercise synthetic base/update/DLC tests.
- [ ] M2: Integrate automatic Unreal allocator, VA region and fixed-rate contracts with Android host fixups; preserve build-ID patches until equivalence is proven.
- [ ] M3: Bounded UnityFS node processing and shader translation parity; preserve existing DMSV bounded writer and compare exact output keys and SPIR-V.
- [ ] M4: Add source readers, LZ5 and other decoder dependencies with malformed-input tests; do not treat unsupported captures as successful.
- [x] M5a: Stage all 107 missing direct-upstream game directories, including 25 with Android registrations, plus 4 registrations for existing matching builds. No existing profile file replaced.
- [ ] M5b: Reconcile existing profile revisions, validate schema, runtime environment keys, build IDs, patches, shader tables and dependency support. Mark candidate-only ports experimental on our fork before promotion.
- [ ] M6: Select compatible Peanuts Native and nxnative profiles after matching engine dependencies; do not enable Apple-only or Switch 2 targets by default.
- [ ] M7: Run Python suite, native link checks, shader tests, and signed builder workflow; record SHA and results.
- [ ] M8: Device validation on Xclipse 940 and Adreno 650; require recompilation and gameplay evidence before changing port status.

## Source import manifest
The source tree objects are imported verbatim from the pinned direct upstream. Its `status` and `tested` fields describe upstream only; they are not our device results. This is a staging branch, not a supported release.

- 01000A001171A000 — 9b7e8e9297c631341256a51092306ce05834dbc4
- 010012101468C000 — e7749245ae1a1347eefca85297abfb8f832d13be
- 010014C011146000 — 77ab2e4f8254e0e799719ea59679b8c6250c04e6
- 010016100A186000 — b7180f2ebdb7e46f6d8b4cdeb478d6b23b1a6026
- 0100199023B2E000 — 650dfd30b194f652de1b61814d375e13c3b14e96
- 010019A01E2F2000 — 1db72309346d1882e8c413407ecc1730aa72e740
- 01001B300B9BE000 — e3c1555e879c805c154aeab94c10966a8e3a2655
- 01001DC025BC4000 — 8ffdc10d91225d41da458cf649d10fc583ef7c34
- 010020D01B890000 — f02966e1f11c8dd75d641d58eea48a200297f25c
- 0100217023F6C000 — 97e847312f9e39f9017cadbbcf3731722df7141c
- 010021C000B6A000 — 5548002f7af696f4e332f62d7309cec2f16caa35
- 010027400CDC6000 — 34ce786914ea9e95c1a4871c6ebe5cfff302b0a4
- 0100276009872000 — fab6b364df78ca2b2cfc4b4454873ec6fa0329f7
- 010029B0118E8000 — 27b1e10e8864d535b907d0733146a01778a2d977
- 010029D00E740000 — aac6403f70a57f1fb70e8bff2c5a04ce4f8ca23c
- 01002D4007AE0000 — c0d66c1f8559c9e70a9f00fa1a2dfba5466549c6
- 01002DA013484000 — 836279ca7a2c680210e09cb93ff9655efcce15e3
- 01002E7016C46000 — 5da593433b1e5a4f8635d433cb9fdeaab71451a9
- 01002F7013224000 — 759f3d24036d29d3686d686c26706cb7f99b5992
- 0100317013770000 — 4742a0521b92e0d886ffab1a06d00bcfa49186d0
- 010031F019294000 — bcdc7a75e3399b32f708878944bec57d54c01d59
- 010032E00E6E2000 — 1d34dea5894b2452b63f6c34e01a439798e1cc14
- 010038600B27E000 — 4f742d4b47ffa0b0b1381788abb3f8b6b78f6647
- 01003AF0200B0000 — a44eb299fbf7f7e5273dcd24e9eecfead15971ac
- 01003E601E324000 — 6558ed2a8a19d4e74593e017c08a86cdcf6ae444
- 01003FD01F22E000 — 9c5b29e28ff5fe1c8a2102f9a05ccba412e2fd54
- 010042000A986000 — 8855ea283bf6241f60d2d007b5b070f4b6bb809d
- 0100429011144000 — 7990b7a2e696c9442752e9bb7f82a7d646c6b246
- 010044500C182000 — c6d429b629129c19ceb2fdc92b9455c5fb30b325
- 0100453019AA8000 — 31ce33e9fa2c785a0b1a4267527323417aa44330
- 010045C014650000 — 3e029e7018a416cc5e438a42f3babeea44bb7c5d
- 010049900F546000 — 09809d61476a491391a51aea730ab377bbfc880d
- 010049900F546001 — e842c25b39359c1fff8ab1f0251994e4d305975c
- 010049900F546002 — b7e77c46de3ba7e89e8aa7f90cc6e96657e1499d
- 0100505021440000 — 04cd9e73f835afeb181d6a32efcbbe90451a895f
- 010056B015FE8000 — 23ca759b26d47db58830edb7f53e45019f54b384
- 01005CA01580E000 — c4249283f7bfb5b6e5efd10ccc863416ff8f4b8e
- 01005FF002E2A000 — 5d557d6f813b4c47da1b9b8f258de37cffe9787f
- 01006000040C2000 — 346b9aeed3524288cb531cd9619bf92dd79e59d9
- 010061D00DB74000 — 97430e659d821a584b5b8928fd4f28e64e7dbfc7
- 010062B01525C000 — 380657ab579504fec1729e80d78fdc2d7020fd46
- 010062E01FE0C000 — dae0e6ddfc867124188dd7cd2b3b31ade894b6cc
- 0100633007D48000 — 156ad2858e25dc12551eb2b6c56b4b74ec9b4cd7
- 010063301BD50000 — cde1f7a2590e7ca431f10abacac3d900bed8d314
- 0100646009FBE000 — 8a3a538f93b24447c2c6432f473a9ea666738e4b
- 010067300059A000 — bf4f95baa2b264ea656788d6fcde80f181c7f26b
- 010069C01AB82000 — 8e5e1ad6577bf3e891d24923082a74c888eccf62
- 01006D0017F7A000 — 4fb3bb05e6898f71d2ca86f24723ec55362df770
- 01006FE013472000 — a6cf5f18e6c5dd6580265c262abfaddc46191704
- 0100726014352000 — 66106b1298fb2ae19e9a88685fa2d7f70eb718a5
- 01007300020FA000 — cae3f3404908d225f37325d5b6833bd0a129559d
- 010076F0049A2000 — 7ee36ba6b087fac1c65038d7c928df79b2df9618
- 01007820196A6000 — c1a4c5fd5ca6e21724792c1154c3e49714c47024
- 01007960049A0000 — ace6d30f87ae99aa4b460d4b0bc96cba9559fc19
- 01007A2027548000 — b7a180f275b20537ddc133a2c3133f1eb5f8942f
- 01007A3009184000 — acad34040b6fd1ef1b4de01d4f4aec8519cbcf64
- 01007AB012872000 — b0f71b8deab0a964343e3f403b2e7dfa1b6c68c6
- 01007BB017812000 — b4912d62a5871cb60a7e7248c022a6733dd7df1e
- 01007E3006DDA000 — 6091d373c1c4ae555e56072303418e079dc216e3
- 010089C01E9CA000 — 75a67ac529fdd99bdc1989a5c9e1661eaed2fd0a
- 01008D9022462000 — 9287619e95653fe25b5560421a82bf92ac87d109
- 01008DD013200000 — fa991e7824e53392633a025e96d8f008647aef66
- 01008F6008C5E000 — ec96ab4b0582e68535ef0f93190ba0709729fb46
- 01008F701C074000 — 144173344a1afda09be7668f13c4ddbb6bcd9b38
- 010092B0091D0000 — b70d73c35cc5a9353c18145c79eb3aff5be83a84
- 01009320084A4000 — a8d7b406df87a03ce552733ad36122891bf030f6
- 0100965017338000 — 263c11525841686c44e15288a743057f7c2e709d
- 010097F018538000 — f1b08925b265c16353715718152e74c71afcbacf
- 01009BC00C38A000 — 7b472986f9282578393c4233c5f04c39217c1a01
- 0100A3501946E000 — c118e4b7dc294b9270768a0928c97fa09f12846b
- 0100A7C01B792000 — 30b4de93b77332ec91acba552a371327e72af131
- 0100AA001415E000 — 5c6e9a0696f77dfeadc11905d49a84dea66bccb9
- 0100AA201415C000 — 0468b30431b86a4c080e30f4734e62fe43b063b6
- 0100ABD01785C000 — b1f93bdd3004b32fe5015058fb55a5c155b30290
- 0100ACD0163D0000 — dceacf21e1e30c0dc2c960c42ee29539f27b868c
- 0100AE00096EA000 — 097dba847b70c5a1545fba70b699fb956092f845
- 0100B7C00933A000 — b37406850642c7457d76c60221aac56ca0dbef28
- 0100B8E016F76000 — e1729bff784396a0d884e179e0154dfa6b3e122d
- 0100BB8017F24000 — 089e58c0be14636dfdc51b6ea94c064007aae607
- 0100BC0018138000 — 5ebac4b517baf51018fcd622141e93250ad03aaa
- 0100BC300CB48000 — 0140fc9d224bf5f36e32501e5e08ed1fb28f8b37
- 0100BC4010896000 — cfbc5a78b38088a2901a0953aa9490d9796af42e
- 0100C1F0051B6000 — e996360a789b3f59644f353c6a192f33e5677952
- 0100C3601518C000 — ebe3cc45616cf33e821187cbb2b70d8a06dc7d49
- 0100C49025D3E000 — cf98b46e753b5e78dd6f7e075f4e431e0716e142
- 0100C510166F0000 — b8f85ea186b1b50bf33a754ba2b9c3d018332ab0
- 0100C9C00E25C000 — 412fc000417f9643b526b9c08301da518c65aaf4
- 0100CA9002322000 — eb7036014f9725e4380b63b96e63ce4be7155292
- 0100CAA026246000 — 639180453498db2595d6093219a026983a096d62
- 0100CC80140F8000 — 54ce237f0562d535eb017088ed2a2bebe4a7f9aa
- 0100CD4012DCA000 — 919e30b6eee65900616a2cc6a202349177603fb2
- 0100D4900E82C000 — d9f269225d1a372d0a6bedab69bff83b72dddf79
- 0100D5B026844000 — 9995ce36dae672ff1f3ce7555fe7036c2965cefa
- 0100D7C01F254000 — 227d701cd8b910bea48c951a83b78c5bceba2e0c
- 0100D7F00FAAA000 — 40a13fc1c6d0c7829c4159b38b69ff892febd671
- 0100DA801624E000 — 2d03b85e8c5cdbba1104f2a95566d87269825e58
- 0100DBF01000A000 — 12533e192b7b41b15afde132527dcbed0d3cdacf
- 0100E000191B4000 — 3da2f5132f52feffefa87602fb2b4fc49688c780
- 0100E8B028B54000 — 955eb5183bd511b46a13cbb8969070f6b2db3f11
- 0100E95004038000 — b7954cbbaa03febf12af31e21def3768afdebfad
- 0100EB100AB42000 — 27e5dedd1fbe5562e55546862b2cb568b303bc06
- 0100EBF00E702000 — 9274abbb39ec2fecf47e7f90dce27efc90ac0456
- 0100EC9010258000 — 647873fccfb60a7ebd6b44f4eb4ef8b2c7dc42e0
- 0100ECB0129BE000 — cbb1eca14e2e8a11d9584bb5cbf74518726dbdb9
- 0100ED7012DB2000 — af2d0b9566fc73136fb211a77514f3992e64a6e5
- 0100F28011892000 — 7e8bc1f1247469bfcc6a8fc3c3aa13958e80def8
- 0100FDB00AA80000 — ec0e799c80211bc48fc5ab7e652705036fcff13f

Existing profile Android registration additions:
- nxnative/dm/games/010055D009F78000/android.tsv — 993eaa0bc22e9c903398adfd67ba5acb6a112dfe
- nxnative/dm/games/01006BB00C6F0000/android.tsv — 370666d921d04f95c78ac950e7a2ac31beb57afc
- nxnative/dm/games/01006C300E9F0000/android.tsv — ba7695eaf388656a326c6a412e639cf667a59e94
- nxnative/dm/games/0100DCA0064A6000/android.tsv — 76240002aa6a74a3c44b0706d49e5ca59fec2e61

Validation command: `python -m unittest discover tests`; APK workflow `.github/workflows/android-apk.yml` via workflow dispatch. Local checkout is unavailable (DNS restriction), so CI is the executable validation gate. No red-green cycle claimed.

## Archive reader checkpoint

Source backports from direct upstream 7e1ea3e: UnityFS node streaming, DrinkBox SHADERS, CRI CPK, EA BIG, Larian LSPK, Octane, ZXNB and empty LINKDATA handling. Retain local spill files and inline IoStore scheduling. Imported upstream synthetic tests; CI not yet run. Include the behavior-based lazy NSO loading test from ff5f69e. Continue with profile schema/dependencies and extraction, allocator/fps, shader translator parity, GLSLC and legacy decoder work.

## Candidate profile schema and validation gate

All 29 new Android registrations now explicitly have experimental status; original upstream status and test device are preserved as comments. The parser accepts upstream documentation and driver/pacing hints without allowing them to override the local runtime's user-selected policies; their behavioral mapping remains open. The integration branch is added to the existing Android Actions push trigger for executable CI validation. No release is authorized.

## DLC selection checkpoint

Port the direct upstream explicit DLC title-ID argument to the shared extractor and caller. Keep strict integrity/recovery and key diagnostics; preflight the selected DLC rather than unrelated package entries. Full merged CNMT selection and real license-only DLC validation are still open. Do not claim the prior ResultFsOutOfRange is resolved without a fresh extraction.

## CI follow-up: 46228252528

Performance branch ff5f69e passed APK workflow 46227730737. Integration CI ran 1010 tests (3 failures, 2 errors, 9 skips). Backport missing BL/CBNZW/MOVX encoders and PlatinumGames sized binding-table reader; synchronize architecture validator with accepted metadata. Preserve all failing assertions. Re-run CI before promotion.

## Shader finalization checkpoint

Adapt upstream semaphore-free forkpool approach to local Vulkan exporter. Preserve original validated SPIR-V/reflection and resolution metadata semantics, deterministic ordering, bounded translation retries, and disk-backed output. Workers return only reflection and paths. Add a serial/parallel byte-equivalence regression. Separate new SPIR-V lowering semantics from this performance-only change until independently validated.

## Unreal detection checkpoint

Import seedds/nxnative 3ea0dd1's FMallocBinned3, engine-region, fixed-rate and FPS target detectors, the checked NSO loader, defined-symbol lookup, and synthetic detector fixtures. Tools can be invoked against extracted modules independently; no automatic code cuts or host hooks enabled yet. The local host's allocator ABI uses x19 and build-ID layouts; upstream uses x0 and fixup-described layouts. Reconcile gate ABI, loader fields, allocator layouts, and FPS ownership before activating automatic patches. Avoid disabling any existing build-specific patches until verified.

## Cross-network profile transfer checkpoint

Imported Crisis Core FFVII Reunion and Sea of Stars profile files byte-for-byte from igawa6/peanuts-native c10d5fe, with independent experimental Android registrations. Added experimental Android registration for Batman Arkham Knight, preserving the direct-upstream profile including depth_mode zero; donor Turnip options are not silently enabled. Large shader metadata uses Git blob reads rather than the Contents API's empty >1 MiB response; destination object hashes match donor hashes. Donor runtime dependencies and gameplay evidence remain separate; Batman requires UE3 shader reader/allocator, Crisis Core requires automatic UE allocator and aligned allocations, Sea of Stars needs shader-union and VA validation. No existing profile file was overwritten. Remaining donor candidates need the same dependency review.

## CI dependency repair and binary SPIR-V patch checkpoint

Runs 46228687728, 46228805351 and 46229029407 reached Python tests. The first assembler/reader/schema failures are gone; Unreal detector tests and parallel export test pass. Remaining errors: missing spv_post required by imported Trails profile, and stale cache-key assertion excluding forkpool although the exporter now imports it. Import spv_post, spv_builder and spv_module and upstream binary patch tests, expose the helper to the rewriter, apply selected profile binary patches before reflection, fail explicitly on unsupported patches instead of silently publishing invalid output. Cache-key assertion now requires exporter dependencies. Text patches requiring external tools remain unsupported on Android; parity lowerings are a separate change.

## M1 merged content selection

Resume from green integration 3429a7c (46229671456). Adapt direct upstream CNMT selection using the local named-NCA boundary; reject missing/ambiguous program-0 content rather than falling back to unrelated program entries. Share the existing strict extractor, including companion byte verification and direct RomFS output. Route explicit merged versions, including v0, and invalidate old heuristic merged-extraction cache entries. Added routing/cache regression fixture. This does not yet discover every embedded DLC, establish actual CNMT fixtures with LibHac, or prove a device extraction. Local clone/network remains unavailable, so the focused red-green cycle could not be run; await CI evidence.

### M2a — automatic FMallocBinned3 integration

- Adapt upstream `ue_malloc.py` constructor detection into a transactional rewriter patch plan. Add separate x0 observation ID, emit/load vtable metadata, validate layout/bounds/gate at runtime, preserve the existing x19 and static-object build-specific hooks.
- Include detector and relocation census in rewrite fingerprints. Add synthetic tests for all constructor calls, original bytes, legacy exclusions, overlaps and data bounds. CI and physical-device execution still required; no claims of working newly detected game builds.
- Automatic VA-region sizing and engine fixed-rate control remain separate tasks; do not replace our pacing or graphics subsystems.

### M2b — fixed simulation-rate integration

- M1 CNMT extraction: all three jobs in 46230897511 passed (host/SPIR-V, real Vulkan raster, APK). Allocator runs 46231424740 and 46231467000 passed both resolution validation jobs; APK result was pending at start of M2b.
- Wire UE fixed-rate detector to emitted fixups and loader; include detector dependencies in the rewrite fingerprint. Require a complete aligned data/bss global and bounded float/flag metadata. Exclude registered timing cuts, existing host rows, frame-step stubs and imported FPSLocker rows. Write only a valid fixed-rate field while bUseFixedFrameRate is active, following existing explicit profile/env target (30/40/60). Do not enable the flag, change unlocked behavior, advertise fixed-only titles as supporting live rate, or change presentation/reconstruction policy.
- Added synthetic metadata and native policy tests; full red-green execution unavailable locally. Verify via CI. Automatic CVar discovery/interval handling and VA-region gate ABI remain open. Sparking! ZERO 2.0.76 cannot be called working until these and encrypted shader extraction are validated.

### M2c — Unreal address region

- Preserve legacy allocator-profile builds; for other Android mains emit a dedicated mutable size-store gate only after detector/overlap checks. Keep the existing read-only observation ABI intact. Correct a proven later constant x1 assignment to consume the clamped register. Existing entry.S restores all eligible registers; no gate-stack ABI import.
- Adapt upstream's virtual-size policy to the local AllocateAddressRegion registry and mapped high-water mark. Only clamp requests larger than the entire alias region; preserve existing explicit sizes. Reserve conservative SDK node/alignment space and later-reservation slack rather than assume all SDK builds have the upstream node-area cuts. Leave requests unchanged and log when no safe capacity is available. These are bounds, not a promise of contiguous guest allocator capacity; SDK-internal reservations are not fully observed.
- Added synthetic rewriter plan and C policy tests. No physical memory expansion or mapping behavior changes. CI/device validation still outstanding, and CVar discovery remains open.

### M2d — detected Unreal FPS and synchronization CVars

- Import seedds/nxnative 3ea0dd1's CVar registration detector and synthetic fixtures (adapted paths). Emit only bounded, distinct t.MaxFPS/rhi.SyncInterval/nvn.SyncInterval metadata. Apply these to both game/render-thread copies only when a fixed-rate field or t.MaxFPS establishes a timing mechanism. Preserve registered cuts, FPSLocker and existing live menu semantics; fixed/detected-only paths use explicit profile/env FPS target, not unlocked mode. Project-specific frame-rate variables and texture pool remain unconnected.
- Full CI passed for the allocator checkpoints 46231424740 and 46231467000. Fixed-rate 46231875702 and address region 46232187364 passed both resolution jobs at this checkpoint; APK jobs pending. New CVar tests/host changes require CI and gameplay validation. Do not claim game support from static detection alone.

### M5 follow-up — Sparking! ZERO 2.0.76 experimental registration

Add the exact v327680 build row from seedds/nxnative 3ea0dd1, retaining v0 and v131072 Android evidence. Use the upstream inline shader labels in addition to the legacy labels. Honor registered version_shaders mappings in Android setup to avoid extracting a second full v0 tree solely for an alternate shader rebuild. Regenerate variant tables only in its work directory. Keep the tested shared memory settings and experimental status. Upstream's Mac PSO manifest/depth-mode prewarm and 120 FPS policy are not imported here; Android gameplay, DLC and shader correctness remain unverified. The merged metadata gate and automatic allocator/FPS paths must be exercised on actual files before promoting.

### M1c — bundled DLC inventory

- Adapt upstream multi-title discovery: combine ticket and readable content-meta header IDs even in NSP, keep all same-application DLC candidates in a merged or DLC-only bundle, including first-level subfolders. Skip unrelated titles; do not use a merged update's filename version as the DLC's version. Preserve the standalone title_of warning API. Explicitly selected base wins over duplicate base files. Count physical dump paths once in storage preflight.
- Keep strict explicit-title AOC extraction. Ticket/header inventory is not proof of valid DLC content. Missing data still fails instead of fabricating license ownership; actual empty data NCA and license-only validation remain open. Embedded update versions still require CNMT selection, and cannot be inferred reliably from ticket filenames alone. Added synthetic scanner regressions. Full red-green not run locally; await CI.

### M6a — nxnative donor profile import batch 1

Imported three complete standalone profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, checking each destination blob SHA against the donor. No existing files overwritten. No Android registration: these source profiles lack Android gameplay evidence and some depend on Mac-only PSO manifests, archive formats, or allocator/layout assumptions. Experimental mode remains available. 124 donor-only directories remain at this pinned revision (Peanuts Native census separate).

- 01004200189F4000
- 0100D440269E8000
- 01007B600D5BC000

### M6a — donor profile batch 2

Three more byte-identical source profiles from the same pinned seedds/nxnative revision, no Android compatibility claim or existing files replaced. 121 donor-only directories remain.

- 01007E100456C000
- 0100D800117F4000
- 010069C00401A000

### M2e — Unreal allocator alignment and UE3 ABI

- Backport upstream Wwise 64 KiB minimum alignment for span-sized allocations, reject invalid power-of-two alignment, and safely shrink aligned blocks without freeing the old pointer before successful allocation. Tested the extracted old alignment policy against the new C assertions: old rule aborts (exit 134) at 64 KiB with a 4 KiB request; new production helper passes locally (exit 0). Full native integration still needs CI. Legacy FFR allocator remains on its established layout.
- Batman 1.0.5 already has the donor's exact constructor-skipping branch. Add the matching UE3 25-slot allocator, 32-bit size entry points and 32-bit size output; verify registered branch word and bounds, preserve vtable headers, avoid overwriting destructor slots where no TryMalloc/TryRealloc exist. No automatic Binned3 patch for this build. UE3 shader reader and real game testing still open.
- Do not import upstream's broad freed-block retention yet; the Vengeance workaround requires bounded accounting and lifecycle tests. DLC scanner first-run 46232853980 failed due to regex and implicit-base bugs corrected in de677f0; corrected run reached signed APK compile. Source clone DNS remains blocked. Profile imports are byte-verified but not device validated.

### M4a — UE3 shader identity prerequisites

Backport the donor shader_key_skip profile contract: validate the range once, use the same NVN1 control-section normalization for split/dedup, Vulkan capture validation, and live NVN SHA256. The default mask is empty. Preserve the original control bytes for translation, and never mask the structural size/stage region. No NVN2 changes. Added synthetic mask and malformed profile cases; CI pending, full red-green not performed locally. The compressed cache reader remains a separate checkpoint.

### M4b — classic UE3 shader cache reader

Adapt seedds/nxnative 3ea0dd1's UE3 code-first and control-first records and 32/64-bit chunk tables, stored/zlib/Oodle blocks, strict totals and trailing padding. Limit routing to BMSG and explicitly named classic shader caches; decode compressed packages into a temporary file rather than accumulate the body in RAM. Detect the compressed cache in Android graphics survey and reuse the local single-worker streaming decoder. No remote ADB streaming or compact/shared XCOM/Arkham Asylum support claimed. Added synthetic package, corrupt-input and scan routing tests. Native gameplay, actual shader-key table regeneration and decoder boot remain unverified. Full red-green not run locally.

M4b follow-up: spill each recognized UE3 shader immediately, flush before deduplication, and explicitly create the scratch directory before decoding. APK run 46233572001 completed successfully for the preceding allocator/profile checkpoint. No local full checkout: git ls-remote again failed to resolve github.com.

### M3 follow-up — Maxwell PRMT

Import the standalone upstream InstEmitPermute.cs from seedds/nxnative 3ea0dd1; remove only the four local placeholder emitters. Existing decoder fields and instruction-table registrations match donor, so do not replace the rest of the translator or Android-specific subgroup behavior. Covers generic byte selection/sign replication and six specialized modes, register/immediate/constant-buffer forms; reserved modes fail explicitly. Add production Vulkan translator regression jobs for all 28 forms/modes, plus reserved-mode refusal. This checks compilation/diagnostics (and spirv-val when installed), not GPU numeric equivalence; donor's Mac/Orin numerical harness is not imported. CI pending; local DNS blocked, no observed red-green cycle.

### M6a — donor profile batch 3

Three additional complete profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified against donor tree. No existing files replaced; Android registration withheld pending backend review. 118 donor-only directories remain.

- 01007D7001D0E000
- 01007CB025C58000
- 010026300BA4A000

### M2f — bounded Unreal small-block retention

Resume from 5e4b8b0. Port the upstream Vengeance 1.0.3 Binned3 recently-freed-node behavior only for main 0a4f14a5c12f470a4d3168a8f2ae6005; no change in retention policy for FFR or other builds. Per-thread 16-entry/32 KiB-block ring, 8 MiB aggregate atomic budget, exact retained bytes released upon actual disposal. Drain on Trim/TLS teardown/thread exit. Small reallocations preserve the original contents until the new allocation succeeds. Invalid same-thread duplicate release is diagnosed. Cross-thread double free remains invalid; this is compatibility retention, not a general use-after-free fix. The budget may decline retention when full, so gameplay under pressure remains unverified.

Local isolated C policy test with immediate-release baseline stub failed the first retention assertion (exit 134); production header passed the same focused test (exit 0, cc -std=c11 -Wall -Wextra -Werror). This is a policy-level check, not full native TDD or a guest execution test. Header SHA256 b0ac4d6602049c5a6752360e9b4b7a3890a40f367be4d20eb3883e340185ec1a. Added the fixture to Python CI. Prior UE3 reader/spill and key mask runs 46234655473/46234736566/46234547486 passed; PRMT build 46235005013 was pending when resumed. Full CI pending.

### M6b — Monster Sanctuary 2.1.0 (Peanuts Native)

Import all 9 donor source files from c10d5fea0463334ce4016501c7cb69366ce526cc, including shader map and PSO pair evidence. Add experimental Android registration; source profile explicitly records a PC pack, not device validation. Preserve donor aspect-plan rows as evidence, no local implementation of untested Fill patches. Verify Unity extraction, memory sizing, and Vulkan shaders before promotion. 37 Peanuts-only directories remain at this pinned revision.

### M2g — profile-selected Unreal FPS variable

Wire the upstream ue_fps_cvar profile contract into Android rewrite scheduling and fixup detection. Vengeance uses Project.FrameRateLimit, which its settings apply to t.MaxFPS; selecting t.MaxFPS alone was incomplete. Only known float FPS CVar names are accepted. Do not silently use another variable if the chosen registration is absent or ambiguous. Include selected CVar and rewrite target in cache fingerprint to prevent stale fixups; retain existing runtime guard and no unlocked-mode changes. Added synthetic constructor and rewrite reuse/invalid-input fixtures. Full CI pending, no full red-green run observed locally. Direct rewriter invocations without profile context still default to t.MaxFPS. Texture-pool CVar remains unconnected.

### M6a — donor profile batch 4

Three more complete profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified against source. No existing files replaced or Android status promoted. 115 native-only source directories remain at the pinned revision.

- 010040701B948000: STAR WARS™: Battlefront Classic Collection (v262144 1.0.4)
- 010050F00BC1A000: Resident Evil (v0 1.0.0)
- 0100A0902789A000: SpongeBob SquarePants: Titans of the Tide (v0 1.4.0)

### M4c — legacy LZ5 local Android decoder routing

Resume from 817bcf5. Runs 46235657044 and 46235893114 completed successfully (retention and profile FPS). The native host already has LZ5_decompress_safe export lookup and late SDK startup serving; the Android preflight rejected all ue_legacy sources. Classify only readable legacy packs with external methods exclusively LZ5 and a defined main export, reuse single-worker local streaming decoder, isolate scratch saves/temp and explicitly mount extracted RomFS. Keep unsupported/mixed codecs, unregistered builds, and remote ADB paths refused. No new codec or guest initialization bypass. Synthetic routing and method tests added; no local full checkout/red-green cycle; CI and DQ XI S actual recompile remain necessary.

### M2h — opt-in Unreal texture pool control

Adapt the upstream r.Streaming.PoolSize behavior to existing CVar metadata and protected memory access. Independently detect the pool (even when FPS is locked by legacy rows); refuse ambiguous/aliased registrations. Runtime only raises positive game/render copies below an explicit DM_UE_TEXTURE_POOL=1..1024 MiB floor; unset/0 leaves defaults, -1 or 0 engine-managed values remain untouched, larger values remain untouched. Compare/exchange prevents replacing a concurrently changed value. No automatic application of Mac profile ue_texture_pool on mobile, no UI toggle, no automatic FFR or 8 GiB pool increase. The 1024 MiB ceiling is a conservative opt-in policy, not a measured device budget. Requires rewritten metadata and an updated host. Isolated C policy test passed locally (cc -std=c11 -Wall -Wextra -Werror; baseline stand-in failed at 512 assertion, exit 134; production header SHA256 9aeca240536edad025d4f0c7c4595ef9331bff7c6f5e302eeb2928e3252fff00, exit 0). Not a full native red-green cycle. Full CI and game validation pending.

### M6a — donor profile batch 5

Three more complete profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified against source. No existing files replaced or Android status promoted. 112 donor-only source directories remain at the pinned revision.

- 01008B900DC0A000: FINAL FANTASY VIII Remastered (v196608 1.0.1_5)
- 0100CCF012E9A000: ENDER LILIES: Quietus of the Knights (v458752 1.1.5c)
- 0100CD701434C000: Twelve Minutes (v0 1.0.1)

### M6a — donor profile batch 6 (multi-program collection)

Import the launcher and both program profiles of Baten Kaitos I & II HD Remaster 1.0.3 together from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1; verified every source blob hash. This is source-only: the Android porter still requires multi-program CNMT routing and runtime switching validation; no Android registration or playability claim. 109 donor-only source directories remain.

- 0100C07018CA6000: Baten Kaitos I & II HD Remaster (v196608 1.0.3)
- 0100C07018CA6001: Baten Kaitos I (v196608 1.0.3)
- 0100C07018CA6002: Baten Kaitos II (v196608 1.0.3)

### M6a — donor profile batch 7 (XCOM 2 Collection)

Import all three program profiles from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified. No Android registration: multi-program switching and compact/shared UE3 shader cache support remain unimplemented and need testing. 106 donor-only source directories remain.

- 0100D0B00FB74000: XCOM 2 Collection (v131072 1.0.3)
- 0100D0B00FB74001: XCOM 2 Collection: XCOM 2 (v131072 1.0.3)
- 0100D0B00FB74002: XCOM 2 Collection: War of the Chosen (v131072 1.0.1)

### M3 follow-up — Maxwell variable-rate register

Resume 0d3ffa7. Port seedds/nxnative 3ea0dd1's SR_VARIABLE_RATE register number 132 and packed 1x1 fragment-size value 0x00010100. The old S2R default returned zero, causing invalid area arithmetic in the upstream documented Switch Sports sea shader. Preserve the existing subgroup and special-register handling. Extend the real Vulkan translator fixture with a live shared-memory store and assert that its SPIR-V contains the expected constant. No GPU numerical/visual validation, and no locally observed red-green run (dotnet unavailable, GitHub DNS blocked). PIXLD sample-index and directed-rounding changes need further backend dependency analysis; Ampere is out of scope for Switch 1 profiles.

### M4d — compact UE3 shader records

Import the pinned seedds/nxnative compact control/code reconstruction for Arkham Asylum, with the existing control-section checks and shader identity rules. Integrate only as fallback for caches without stored control magic, using find() for bytes and memory maps. Spill each reconstructed payload immediately and flush via the existing classic cache reader. Import donor fixtures for single/two-module records, aligned constants, short metadata and malformed lookalikes. No shared UNIS buffer support in this checkpoint. No actual game data or full local red-green verification (dotnet/DNS limitations); CI and device validation outstanding.

### M4e — shared UE3 shader buffers

Adapt seedds/nxnative's UniShaderBuffer and UNIS v1 independent control/code offset records. The sidecar owns sibling GlobalShaderCache/RefShaderCache jobs once and preserves the sibling labels. Map both sidecar and sibling bodies; use disk-backed package decode and immediate payload spill. Validate export bounds, arrays, offsets, lengths and stage. Add source survey of sidecars plus synthetic offset/dedup/malformed/scan routing tests. This does not implement XCOM multi-program boot or establish game support. Full CI and real-cache verification pending.

### M6a — donor profile batch 8

Four more complete profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified against source. No existing files replaced or Android status promoted. 102 donor-only source directories remain at the pinned revision. LZ5 and pool CI runs 46237205319/46237354846 passed; later Maxwell/UE3 CI is pending.

- 010036F01AE9E000: Pentiment (v131072 1.3.2)
- 010049901D704000: Shin chan: Shiro and the Coal Town (v131072 1.0.2)
- 010065301A2E0000: Star Ocean: The Second Story R (v196608 1.1.0)
- 01006CB010840000: Oceanhorn 2: Knights of the Lost Realm (v65536 1.1)

### M6b — Battle Brothers 1.14.0 (Peanuts Native)

Import all 9 source files from c10d5fea0463334ce4016501c7cb69366ce526cc, verified by Git blob identity. The donor documents gameplay, save/load and 9 add-ons on Motorola Adreno 829 (Turnip Gen8 V39, also system Qualcomm Vulkan), 11 GiB RAM. Register experimental on this fork only; do not transfer donor playability to Xclipse 940 or Adreno 650. Donor notes one unsupported advanced blend-state call; nine DLC still require validation. 36 Peanuts-only directories remain before overlap reconciliation. Compact reader initial run 46238111106 had one NameError from imported fixture using unavailable shader() helper, corrected in 4713233; its successor and shared reader passed resolution jobs, APK pending. Cross-repository tree reuse failed GitHub 422, so bulk transfer still requires individual source blobs.

### M3 follow-up — Maxwell sample-index input

Resume 91d85c8. LZ5 and pool builds 46237205319/46237354846 passed; variable-rate, corrected compact UE3 and shared UE3 runs 46237974843/46238160912/46238271411 passed. Bounds follow-up CI pending. Selectively backport seedds/nxnative's PIXLD.MYINDEX RZ,0/PT fragment form, preserving other diagnostic paths and existing enum ordinals. Add SampleId I/O mapping and SPIR-V capability only when used. Android already enables supported physical-device features; record sampleRateShading and reject a requiring guest module with a diagnostic when unsupported, rather than emitting invalid SPIR-V on an incompatible device. Add synthetic live fragment output fixture validating SPIR-V decoration and capability. Local dotnet/spirv-val unavailable and GitHub DNS blocked, so no observed full red-green cycle. CI and MSAA rendering validation required. No global pacing or reconstruction changes. Directed rounding still needs separate audit.

### M6a — donor profile batch 9

Three more complete profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified against source. No existing files replaced or Android status promoted. 99 donor-only source directories remain at the pinned revision.

- 01000B20117B8000: Re:ZERO -Starting Life in Another World- The Prophecy of the Throne (v0 1.0.0)
- 010070E022546000: Fate/hollow ataraxia REMASTERED (v131072 1.0.2 b723)
- 01008F4014A74000: UnMetal (v262144 1.2.0)

### M6a — donor profile batch 10

Three more complete profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified against source. No existing files replaced or Android status promoted. 96 donor-only source directories remain at the pinned revision.

- 01002620102C6000: BioShock 2 Remastered (v65536 1.0.2)
- 010063100B2C2000: Cytus α (v393216 1.0.6)
- 01004680124E6000: Bloodstained: Curse of the Moon 2 (v327680 1.3.2)

### M6a — donor profile batch 11 and exact remaining inventory

Three complete non-overlapping Switch 1 profiles imported, hash verified, no new Android registrations. Pinned donor source license texts preserved under nxnative/upstream-licenses (included by APK assets). The remaining inventory is [2026-11-29-upstream-profile-inventory.tsv](2026-11-29-upstream-profile-inventory.tsv), generated from complete Git trees, excluding already present game.tsv paths. It records 128 donor rows, 113 unique missing IDs, per-profile byte size, and exact game.tsv blob IDs. Non-Switch1 IDs, overlapping donors and profiles above 5 MiB are flagged for review, not skipped silently. APK build_assets.py copies the entire nxnative tree, so indiscriminate large/unsupported imports would inflate both APK and unpacked tool tree. 5 MiB is an inventory triage threshold, not a runtime limit. Inventory does not claim compatibility or reconcile existing profile versions. No automatic import workflow with repository write credentials was introduced.

- 0100BC60099FE000: Iconoclasts (v65536 1.15p)
- 0100830004FB6000: L.A. Noire (v131072 1.2)
- 0100D71004694000: Minecraft for Nintendo Switch (v10747904 1.26.62)

### PIXLD CI fixture correction

Run 46239129441 passed host/SPIR-V and real Vulkan raster jobs, but APK unit suite ran 1082 tests with 1 error and 9 skips: test_dmsv.HostReader's extracted vk_shader_q harness had no V.has_sample_rate state. Supply an enabled-by-default mock device field and exercise both feature states with a sample-rate capability plus unaffected shaders. Keep the production rejection guard. This is a fixture compile correction and a new behavioral assertion, not a verified device fix. Corrected CI pending; bounds follow-up 46238342555 passed fully.

### M3 — FP32 compare flush-to-zero

Resume 81a1cdf. Its corrected PIXLD CI passed both Vulkan resolution jobs, APK pending at start. Backport donor FCMP/FSET/FSETP .FTZ flag propagation, preserving our existing comparison lowering and FP64 paths. Implement bit-level signed-zero classification to avoid reliance on host denormal mode; skip redundant classification when the other operand is a proven normal nonzero constant/infinity. Add live FSET and FCMP flagged/unflagged synthetic translation cases, check emitted classifier and SPIR-V validation. No global float controls, normal unflagged arithmetic, or directed rounding changes. Local dotnet/spirv-val absent and repository DNS still blocked; test red/green not observed. Full CI pending. Directed FADD/FMUL/FFMA error-correction remains separate because the donor algorithm documents denormal limitations and Apple-specific precision assumptions.

### M6a — donor profile batch 12

Three complete source directories imported from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified. No existing files overwritten or Android status promoted. Remaining inventory updated in the same commit: 110 unique IDs. 

- 01004B800AF5A000: Bloodstained: Curse of the Moon (v131072 1.1.1)
- 01008CB0156BC000: The Legend of Heroes: Trails into Reverie (v262144 1.0.4)
- 0100EA300DE6E000: Réussir : Code de la route (v65536 1.0.1)

### M1d — exact merged update version inventory (uncompressed registered builds)

Use the same strict LibHac CNMT reader and program-0 resolution as merged extraction in a metadata-only --merged-meta mode. Refuse duplicate version metadata, missing/ambiguous program NCAs and unrelated title records. Registered Android builds now inventory uncompressed merged dumps before selecting the requested/default version; this supersedes filename tags and newest-profile guesses and reuses the already built extractor. Explicit mismatched requests fail with the actual version list. No ExeFS/RomFS extraction during discovery. Preserve the lightweight inspect UI and compressed/provisional paths for now: those still use preliminary heuristics until a space-aware inventory can be integrated without redundant decompression. Separate update selection unchanged. Added parser and version selection fixtures; real merged fixtures and full native CI pending. Local .NET unavailable; no observed red-green cycle.

### M1e — read-only PFS0 header compatibility and structural validation

Resume b53bb00. Corrected PIXLD run 46239536762 completed successfully; FTZ and merged discovery passed both Vulkan validation jobs, APK pending at start. Backport seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1 PackageStorage: validate every PFS0 entry's original payload range and filename offset, synthesize only a missing final filename NUL through a virtual header, preserve original bytes and payload, no integrity bypass. Limit header allocation to 64 MiB for mobile (explicit defensive bound, not a format limit). Maintain existing XCI prefix/decoy detection and error classification for unrelated exceptions. Add synthetic tests through production OpenNsp for valid and unterminated names, immutable payload, short headers, out-of-range names, truncated data and overflow. No game data or keys required. Full CI pending; .NET unavailable locally, so red/green not observed. Does not establish that this caused the earlier game-specific LibHac range failures.

### M1f — compressed merged metadata inventory without decompression

Backport the upstream NCZ header-only inventory approach. Standard NSZ/XCZ keep CNMT NCAs uncompressed and preserve the first 0x4000 bytes of other NCAs. Only --merged-meta accepts this bounded header view for content-ID/program validation; actual extraction still uses full verified decompression. Reject short NCZ headers and compressed Meta NCAs explicitly, never read program data from a header-only view. Enable the metadata path for known-profile compressed merged dumps. No full-game temporary allocation for discovery. Synthetic tests check normal extraction does not admit NCZ, the inventory view has the expected size, source bytes are unchanged, and malformed/unsupported metadata fails. Provisional survey and lightweight inspect UI still need reconciliation. Real compressed CNMT fixtures and full CI pending; local .NET unavailable, red/green not observed.

### M6a — donor profile batch 13

Three complete source directories imported from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified. No existing files overwritten or Android status promoted. Remaining inventory updated in the same commit: 107 unique IDs.

- 010064800F66A000: Borderlands: Game of the Year Edition (v131072 1.0.2)
- 0100801011C3E000: Persona 5 Strikers (v0 1.0.0)
- 01008F2005154000: South Park: The Fractured But Whole (v327680 1.05)

### M6a — donor profile batch 14

Three complete source directories imported from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified. No existing files overwritten or Android status promoted. Remaining inventory updated in the same commit: 104 unique IDs.

- 010023301E41C000: Fate/stay night REMASTERED (v589824 1.4.1)
- 010055700CEA8000: SD GUNDAM G GENERATION CROSS RAYS (v720896 1.6.3)
- 0100A8E016236000: Kirby's Dream Buffet (v0 1.0.0)

### M3 — Maxwell FMNMX signed-zero ordering

Resume aa608a2. Port the pinned nxnative FP32 min/max signed-zero tie-break: -0 sorts below +0 in both operand orders. Preserve the existing FP64 and FTZ comparison paths; do not globally change Vulkan float controls. Use integer bit classification and skip the tie-break for known nonzero operands; retain original host min/max for nonzero and NaN cases. Add live synthetic register-form translator fixtures for min and max, asserting the emitted signed-zero classifier and bit operation. No claim of numerical GPU execution validation. Local dotnet/spirv-val absent and GitHub DNS blocked; CI pending, no observed red-green cycle. Directed rounding remains open.

### M6a — donor profile batch 15

Three complete source directories imported from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified. No existing files overwritten or Android status promoted. Remaining inventory updated in the same commit: 101 unique IDs.

- 0100777022394000: Cozy Land (v0 1.0.0)
- 01008D300C50C000: Super Nintendo Entertainment System – Nintendo Classics (v1966080 6.0.0)
- 0100990011866000: Aokana - Four Rhythms Across the Blue (v65536 1.01)

FMNMX fixture refinement: source X and Y thread coordinates in a 2D workgroup instead of reading the same register twice, so optimizer equivalence cannot trivially remove the tie-break. This is a test robustness change; no production behavior altered.

### M6a — donor profile batch 16

Three complete source directories imported from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified. No existing files overwritten or Android status promoted. Remaining inventory updated in the same commit: 98 unique IDs.

- 0100354017668000: A Little to the Left (v1179648 3.6.0)
- 010042D00D900000: LEGO® Star Wars™: The Skywalker Saga (v589824 1.10.0)
- 0100F9600E746000: ESP Ra.De. Ψ (v327680 1.4.1)

### M5b — existing-profile reconciliation census

Inventory all non-identical and one-sided files for profiles already present in both local and pinned donor trees. [Existing profile reconciliation](2026-11-29-existing-profile-reconciliation.tsv) is a point-in-time census at 347eaf6c439351f365f42cde6e741e097f72b75f (1830 file-level differences/one-sided records; 84 nxnative and 80 Peanuts game.tsv differences). Hash differences include comments and are not proof of a behavioral defect. Keep local-only Android metadata and local patches unless equivalence is established; do not blindly replace entire directories or large Apple-only PSO tables. Spot checks: BOTW 1.9.0 and TOTK 1.4.3 build/version rows match nxnative. Sparking ZERO intentionally preserves v0, v131072 and v327680 rather than upstream's sole v327680. 13 Sentinels Asia game.tsv differences are comments/format only. NieR Automata 1.0.3 build and patches match; donor adds depth_mode, present_interval and fps_target rows, which require Android pacing/LSFG review before enabling. Apollo Justice has a different v65536 executable and shader grouping: requires version-specific dependency reconciliation rather than overriding v0. Existing direct-upstream Android candidate status already experimental in sampled registrations. No profile behavior changed by this census.

### M7 — deterministic recorder-drain timeout regression fixture

Resume 32a3be6. Run 46241271330 passed both Vulkan jobs, but APK unit tests failed (1094 tests, 1 failure, 9 skips) in test_vk_dq_drain. The existing mock signals ETIMEDOUT before vk_dq_drain samples g_rd; releasing FIRST immediately allows completion before that sample, yielding the legitimate "target already retired" diagnostic. The fixture now waits for the actual production timeout log before releasing the gated recorder. Preserve assertions for a genuine incomplete recording and exactly one timeout; no production queue, timeout or shader behavior changed. Existing failure observed in CI; corrected full suite not yet verified. PFS0 and compressed CNMT runs 46240525346 and 46240643185 passed fully.

### M6a — donor profile batch 17

Three complete source directories imported from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, byte-verified. Collection main and secondary program kept together; no Android multi-program runtime claim. No existing files overwritten or Android status promoted. Remaining inventory updated in the same commit: 95 unique IDs.

- 01007C50132C8000: Ace Angler: Fishing Spirits (v589824 1.2.3)
- 010099801C4FA000: METAL GEAR SOLID: Peace Walker - Master Collection Version (v131072 1.3.0)
- 010099801C4FA001: METAL GEAR SOLID: Peace Walker - Master Collection Version (Game) (v131072 1.3.0)

### M1g — exact provisional merged survey version

Previously an unregistered merged title was surveyed before metadata inventory; survey() could read the newest embedded update but return invented v1 (or a filename tag unrelated to the actual extraction). Read strict CNMT inventory before the experimental profile path, select an actual embedded version, pass the exact version to --merged --version in the manifest survey and register that version. Cached provisional profiles with a different package version are refused with a regeneration instruction (never silently delete edited profiles). Correct the cached survey path to the private work root used by survey(). For mixed merged and separate updates, require an explicit embedded selection rather than guessing which base/patch combination to survey; ordinary non-merged selection unchanged. Added a focused version-selection fixture; full CI and actual provisional merged game testing pending. Local checkout/.NET unavailable; no observed full red-green cycle.

M1g follow-up: keep the actual selected embedded source in provisional extraction even if a same-version sibling update is present. Added a source-precedence assertion. Registered version-selection behavior unchanged. CI pending.

### M6a — donor profile batch 18

Imported the complete Axiom Verge (0100052004384000), Bridge Constructor Portal (010016E004796000), and FIFA 23 Legacy Edition (01001C8016B4E000) profile directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1. Verified each imported blob against the donor tree. No Android registration or device validation. Bridge Constructor Portal is a candidate for eventual license-only DLC testing. There are 92 unique donor-only IDs remaining.

Baseline Android run 46242200368 passed both Vulkan jobs and failed in the APK test step. The 11 merged-dump tests passed locally. The APK job failure still needs diagnosis.

### M7 — Android baseline restored

Verified the remote starting head as `813036d3a8a85aa38cb0fa7a1d4f517935b2cd8e`. At that point the latest listed [sync-branch run](https://github.com/Ragnarok93/nx2androidX/actions/runs/46242200368) was on `407060da4d18b18407d71f8c34f2976324e85dc6`. It ran 1,095 tests, with one error and nine skips. `test_porter.Experimental.test_32bit_reused_provisional_profile_refused` expected `BuildError` matching `32-bit`. It hit an unset `Port.fam` first, and its test NPDM was also outside the production survey directory. Reproduced that exact exception on CPython 3.14.10 before editing. The fixture now sets a non-merged family and writes the NPDM below the private build root.

- Fix commit `16f540e684189d330a160e8da9551446b5bc79b3`. Focused command `uv run --no-project --python 3.14.10 --with-requirements requirements.txt python -m unittest discover -s tests -p test_porter.py -k test_32bit_reused_provisional_profile_refused` passed. The corresponding `-p test_merged_dumps.py -v` passed all 11 tests.
- [Android CI](https://github.com/Ragnarok93/nx2androidX/actions/runs/46244089139) passed both Vulkan jobs, `dotnet restore nxnative/dm/tools/nx_extract/nx_extract.csproj`, `python -m unittest discover tests` (1,095 tests, nine skips), signed APK assembly and signing verification. Native link smoke identified Git `16f540e684189d330a160e8da9551446b5bc79b3` and ELF build ID `a5c7c019dd89353f`.
- Local Vulkan commands `python3 -m unittest discover -s tests -p 'test_resolution*.py' -v` (73 tests), both embedded compute shaders with `spirv-val --target-env vulkan1.0`, and `python3 tests/run_vk_resolution_raster.py` and `python3 tests/run_vk_spatial_upscaler.py` passed. On the local Debian/GCC toolchain `--gsr2` needed the POSIX feature-test macro for `setenv()` and `unsetenv()`. The full GSR 2 probe passed locally with the macro. This file is a desktop test fixture.
- No S25 FE or S20+ evidence for this checkpoint. Next, verify directed arithmetic and provisional extraction as independent changes.

### M3 — directed Maxwell FP32 arithmetic

Adapted the Maxwell instruction forms from pinned donor ancestor `seedds/nxnative c22f30a3f9541c48260261989b77a04cf4eefb8f`. The donor's float residual method documents denormal differences and assumes Metal behavior. The Vulkan implementation uses the exact finite significands, a two-word aligned sum with a sticky bit, and one final directed quantization. FMUL incorporates its power-of-two scale into the exponent. FFMA aligns the full 48-bit product with the addend before rounding. Register, immediate and constant-memory forms that encode a rounding mode are wired. Directed FTZ keeps the sign on flushed inputs and outputs. Nonfinite arithmetic uses the existing SPIR-V floating operation. RN, FP64 and FMNMX keep their existing lowering. The Android shader cache already fingerprints the translator sources or packaged binary inventory.

- `dotnet build nxnative/dm/gfx/tools/dmsh_xlate/dmsh_xlate.csproj -c Release -o ../translator-test -m:1 --no-restore` passed on .NET 10.0.404.
- `NX2A_TEST_VULKAN=1 python -m unittest discover -s tests -p test_maxwell_rounding.py -v` on CPython 3.14.10, Khronos validation and Mesa Lavapipe passed both tests. Eleven live translated modules passed `spirv-val --target-env vulkan1.3`; eight variants ran 128 rows across all three directed modes. All 3,072 finite results matched the exact rational oracle bit for bit. Coverage includes signed zero, subnormal boundaries, large exponent gaps, halfway values, exact and near cancellation, overflow, scaled multiply and single-round FFMA. The real Vulkan workflow runs this fixture.
- Physical Xclipse 940 and Adreno coverage, shader throughput sampling and nonfinite payload parity remain open. The donor LDC offset change `2da2c1456d09f728b3accbe09c9300b96ca8c2e4` is the next Switch 1 candidate. Audit its constant-buffer fold bounds together with the instruction fix, then exercise the donor fixed and negative live offsets. Ampere-only instructions remain outside the Switch 1 scope.

### M1g — provisional compressed merged build selection

The normal Android porter represents an omitted version as an empty string. Provisional discovery passed that string as an explicit CNMT version and rejected the build. Normalize the option before selection. The new fixture drives `Port.inputs()` and `Port.extract()`, with real NSZ decompression and a synthetic extractor/survey boundary. It verifies metadata before decompression, a misleading filename version, the default exact CNMT version, the explicit same-version external sibling, a stale cached profile whose local edits remain intact, and version-matched extraction. This leaves the registered path unchanged.

- `uv run --no-project --python 3.14.10 --with-requirements requirements.txt python -m unittest discover -s tests -p test_merged_dumps.py -v` passed all 12 tests. The focused case first reproduced the omitted-version failure.
- The earlier directed-rounding checkpoint is `08ee241dd8e792f8ed056fc5c4e43e86a94feb0e` ([Actions](https://github.com/Ragnarok93/nx2androidX/actions/runs/46244894762)). Local suite at that checkpoint ran 1,097 tests, eight NDK-header skips. Local setup used .NET 10.0.404 with serial MSBuild, JDK 21, Lavapipe, and leak detection disabled due to sandbox ptrace restrictions. The independent Android workflow provides the complete native-link and signed APK gate.
- Genuine CNMT/game payloads, secondary-program launch and Portal Proficiency remain open. The extractor currently resolves only program index 0 on the merged path. The AOC path requires a matching Data/PublicData NCA and strict RomFS checks. Portal Proficiency (`010016E004797001`) requires a legitimate dump to establish whether it has an empty verified Data NCA or uses a different verified package representation. Do not create ownership from a filename, ticket name or extraction failure.

### M6a — donor inventory baseline and batch 19

Enumerated both pinned donor trees with `git ls-tree -r` and subtracted local `nxnative/dm/games/<id>/game.tsv` paths at the verified resume head. The result matched all 107 inventory rows and 92 distinct missing IDs, including donor revision and `game.tsv` blob IDs. Added independent source-import, Android-registration, recompilation and device-validation columns and a decision on every row. Imported three complete pinned `seedds/nxnative` directories. Verified each of the nine files with `git hash-object` against the pinned Git tree.

- `01006BD001E06000` Minecraft: Nintendo Switch Edition, v1114112 (1.0.17).
- `0100D2C024D06000` Love Is All Around 2, v131072 (1.16.0.223).
- `0100DCD01525A000` Persona 3 Portable, v131072 (1.0.2).

89 unique IDs remain in the baseline census. Recompute by filtering rows with `source_import=pending`; imported rows remain as receipts. No Android registrations, recompilations or device claims from this batch. Next, stage the uniquely sourced Switch 1 profiles in batches, then resolve duplicate donors, large assets and existing Android overrides individually.

### M3 — Maxwell fixed and register-relative LDC

Backported the Maxwell and bounds portions of pinned donor ancestor `2da2c1456d09f728b3accbe09c9300b96ca8c2e4`. LDC with RZ reads the full unsigned immediate byte address. A real base register retains the signed displacement. Constant folding now checks the entire unsigned computed index against the constant-buffer bank before forming a packed operand. Operand packing also rejects an out-of-field offset or slot. The prior translator's live fixture produced a spurious c7 binding from the c0 access. The corrected translation retains only the intended c0 binding.

- `NX2A_TEST_VULKAN=1 python -m unittest discover -s tests -p test_maxwell_rounding.py -v` passed both tests. Validated all 12 emitted modules with `spirv-val --target-env vulkan1.3`. Lavapipe readback returned the loaded words for 0x8448 and 0x100 - 0x40, then zero for the out-of-bank load. The directed arithmetic suite still passed all 3,072 comparisons. Native Android regressions remain open.
- Baseline profile import checkpoint `aab6530084ed4a5708c33348aeb47525d06c5717`; provisional selection checkpoint `4193e828d21f402524cc557e7028fe34b35149da` ([Actions](https://github.com/Ragnarok93/nx2androidX/actions/runs/46245017403)). The pinned translator still requires audit of Maxwell-relevant 64-bit conversion, comparison lowering and any Android-specific dependencies before marking M3 complete.

### M6a — donor profile batch 20

Imported 8 complete pinned seedds/nxnative source directories. Verified every uploaded blob SHA against the donor and preserved each file mode. 81 distinct donor-only IDs remain pending. Android registration, recompilation and device validation have no new evidence.

- `01007330027EE000` — donor tree `7dbc43e442f6692c72081b569018dd7ba7e5c0a0`
- `0100ED400EEC2000` — donor tree `a017d7ad697311621a90b2a7657a37a5d5c7f0b4`
- `010025801CEA8000` — donor tree `6398b953b7a0640f1045f294bb384b382d2309ba`
- `01007F600B134000` — donor tree `edc3e0431e3ea65d050190356cfff1e8660ca6a9`
- `010087701B092000` — donor tree `60ef5d983c20802458f6c7c9e73070f22a61dd00`
- `0100E910103B4000` — donor tree `398159f9844171a8dff4ee8d350b9aa543e6975f`
- `010081A00EE62000` — donor tree `9800f649c5ddbbf80d95aaeb4299cbba196c8b4a`
- `0100A250097F0000` — donor tree `4fdce871763c30c00c8226aa833d86c7adddfc64`

Next, continue source import and record any patch dependencies before registering a port.

### M6a — donor profile batch 21

Resume verified `4ea4a2b9164ec1a6150c114f880e66757faa8645` (seven commits ahead of 813036d3). Imported three complete pinned seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1 source directories. The contents API returned all 12 original blobs; uploading them to this repository returned identical SHA values, and file modes were retained. Inventory rows, file counts, byte totals and game.tsv blob IDs matched the pinned trees. No existing profiles or Android runtime code changed. 78 distinct donor-only IDs remain pending.

- 010095300B6A4000 — South Park: The Stick of Truth 1.01 (v65536), tree 806a105464cffebc190c9144ed37aad1ec4a3878; fingerprinted Onyx 60 FPS patch, OAF reader and Android pacing/memory need validation.
- 01006BB00800A000 — NARUTO SHIPPUDEN: Ultimate Ninja STORM 3 Full Burst 1.0.1 (v65536), tree c40bafd973e6a281294efe5a9a0cbeecb2761d05; fingerprinted CyberConnect2 60 FPS patch, CRI CPK reader and Android pacing/memory need validation.
- 0100FE701475A000 — Teenage Mutant Ninja Turtles: Shredder's Revenge 1.0.9 (v589824), tree 250ea90aae0444a1c4a8c7a0accc10b3a452ffbe; fingerprinted offline EOS null-lobby fix and duplicate SDK module loading require Android validation.

CI observations: [46244089139](https://github.com/Ragnarok93/nx2androidX/actions/runs/46244089139) confirmed all three jobs successful; [46244894762](https://github.com/Ragnarok93/nx2androidX/actions/runs/46244894762) and [46245017403](https://github.com/Ragnarok93/nx2androidX/actions/runs/46245017403) also successful. At inspection [46245186555](https://github.com/Ragnarok93/nx2androidX/actions/runs/46245186555) was in progress. No fresh executable tests or device validation in this session: local git ls-remote failed with DNS resolution, .NET/spirv-val absent, no checkout or connected phone. Source verification only. Next: inspect latest CI, audit Maxwell 64-bit conversion/comparison candidates, continue unique donor imports and retain separate Android registration/recompilation/device gates. Do not merge into the performance branch.

### M6a — donor profile batch 22 and M3 comparison audit

Resume verified `63aa317e3b0b3f323caa132b73fd1ae31abbcace`. Six unique pinned seedds/nxnative directories imported from 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1. All 18 source blobs were individually fetched in base64 and uploaded with exact matching Git SHA; original modes preserved. Inventory source import only; no Android registrations or runtime changes. 72 distinct donor IDs remain.

- 0100BF500207C000 — Bloodstained: Ritual of the Night 1.60 (v851968), tree 1ebc529debfc6ddf0eee909c6e02b2d98403fdf7. Unreal alias-region sizing, depth mode, shader archives and FPS limiter need Android validation.
- 01009A9012022000 — Atelier Ryza 2: Lost Legends & the Secret Fairy 1.0.7 (v458752), tree 736ef02e4531397cc38bdf4b3bb06b34797b472e. KTGL shaders, verified DLC and 30 FPS game-time semantics need Android validation; do not force display-rate pacing.
- 010057A01E4D4000 — TSUKIHIME A piece of blue glass moon 1.0.2 (v131072), tree 2ce91db40fb13f64bc603b8b05ab9ff6d8021ca6. GLSLC and movie subsdk modules, MRG archive handling and Android launch need validation.
- 0100D5501857E000 — Sam & Max: The Devil's Playhouse 1.8.0 (v524288), tree 4db47746d48135f3eec5b098978e498c63cda031. TTARCH2 reader, depth mode, episode transitions and save/reload need validation.
- 010095E018944000 — Atelier Ryza 3: Alchemist of the End & the Secret Key 1.6.0 (v524288), tree 7a331f0baab9cd6f381a4fd27977c2aa94572d96. KTGL shaders, display pacing and verified license-only DLC candidates 400/401 need Android validation.
- 01006DC010326000 — BRAVELY DEFAULT II 1.0.0 (v0), tree b0558e8b8c58d516a2fc334d1cc6a3c236c3561b. UE4.23 shared region gate, FPS limiter, depth mode and shader archive compatibility need Android validation.

M3 source audit: Maxwell InstEmitConversion.cs is byte-identical to pinned donor (4b917c1eb38145a65ced000d60a02f57d9370a61). Existing SPIR-V conversion generators already emit FConvert / ConvertFToS / ConvertFToU for FP64 paths. This is source parity, not a numerical validation. Donor InstEmitFloatComparison.cs reduces unordered LTU/LEU/GTU/GEU/NEU to negation of ordered opposites and eliminates redundant constant NaN checks. Local SPIR-V Instructions.cs maps CompareNotEqual to FOrdNotEqual, but ConstantFolding.cs uses C# x != y for FP32 constant operands (true with NaN), unlike ordered inequality. Do not blindly backport the comparison optimization; first verify a live constant-vs-dynamic NaN fixture, inspect all optimization/rewrite paths (including boolean inversion), then fix ordered folding if reproduced. Test all 16 compare conditions, FP32/FP64 where supported, signed zeros, NaNs, infinity, FTZ subnormals and predicate inversion. Preserve Android integer-bit FTZ and signed-zero lowering; no donor Metal residual arithmetic, Ampere-only features or global FP mode changes. Source-only audit, no translator edit or claimed executable regression result.

CI: latest listed [46245186555](https://github.com/Ragnarok93/nx2androidX/actions/runs/46245186555) completed successfully for 2707d3d908edd4c953d39060ebf69eedeeea3f16, 1098 tests with 10 skips; native ELF 530bf0251fb47380, signed APK and runtime source stamp verified in prior session. No workflow dispatched for this source batch. Fresh local environment check: git ls-remote failed with DNS resolution; dotnet, spirv-val and adb not on PATH. Next: continue unique source imports, execute NaN comparison regression on a toolchain-enabled checkout, then multi-program and verified AOC tests. No integration merge.

### M3 — live FSET comparison regression fixture (test-only checkpoint)

Resume 48bf93bb3a51ec1f252a0ea20c10cf35132a05de. Added tests/test_maxwell_comparison.py, using the existing production Maxwell translator and real Vulkan SSBO readback harness. Encodings checked against InstDecoders.cs, InstTable.cs and InstEmitMove.cs: MOV32I, FSET register form, BF destination, PT AND/XOR, FTZ bit. All 16 FComp modes, FTZ off/on, dynamic values, literal qNaN versus RZ (constant folding), and inverted predicate results; signed zeros, infinities, NaNs, subnormal boundaries and ordinary finite values. 32 shader modules, 17 rows, three output words per dispatch. Independent spirv-val required for GPU gate. Wired focused test into the existing real-vulkan-raster workflow. No production code changed, so this candidate may intentionally expose the ordered NE folding defect. Do not mark CI green or fix until observed red.

Source audit: Optimizer.cs repeatedly runs ConstantFolding before Simplification and propagates MOV32I copies; after DoubleToFloat, the final optimization pass runs again. Simplification's CompareNotEqual special case is unflagged integer only. FP64 hardware versus soft conversion and FSETP destination-predicate coverage remain separate tests. Expected failure candidate is cond=5 with folded NaN/RZ (C# != true, SPIR-V ordered NE false). No observed red-green cycle: local git ls-remote returned DNS failure, .NET, spirv-val, ADB and gh absent. The GitHub connection provides no workflow dispatch operation. Run `NX2A_TEST_VULKAN=1 python3 -m unittest discover -s tests -p test_maxwell_comparison.py -v` in the existing Lavapipe CI environment; confirm failure is the folded result, then minimally fix ordered folding and rerun before considering donor comparison optimization. Latest prior CI remains 46245186555 on 2707d3d9, not current HEAD. Inventory unchanged at 72 pending IDs. No integration merge.

### M6a — donor profile batch 23

Resume b7ae762d9cf239da8da4ce1529f2c82941a0663c. Four complete uniquely sourced pinned directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, 16 blobs byte-verified using matching Git SHA on upload; preserved modes, no existing directories overwritten. 68 distinct donor IDs remain pending. Source status only; no Android registration or gameplay status promoted.

- 01003F800CF5C000 — NARUTO SHIPPUDEN: ULTIMATE NINJA STORM 4 ROAD TO BORUTO 1.1.0 (v65536), tree 1173adabeafd0dd638952a650f48f874fad45059. Fingerprint-gated MATCH_STUBS with nso_asm helpers, CRI CPK, GLSLC capture, Scaleform input and 60 FPS pacing need Android review.
- 010075D00E8BA000 — Alien: Isolation 1.1.5_64113 (v327680), tree 5b57cb307e2d8b6228f6f633ceb76bcc1fac56cc. NVN shader cache, runtime shader compiler, zero depth and display-rate pacing need Android validation.
- 0100A0800E9C4000 — The Witcher 3: Wild Hunt — Complete Edition 4.04b (v458752), tree 7cdc03acbe81ae11c2c5f79e57a892aa0ebb11de. 49 GiB minimum guest alias VA demand, REDengine shader caches, depth and display pacing require Android VA/physical-memory separation checks.
- 0100E870163CA000 — Batman: Arkham Asylum 1.0.1 (v65536), tree f045d19e890a9a5270bb106bfa3f4610680f39fc. UE3 compact/dual-module shaders, Oodle and dirty CPU texture uploads require Vulkan dependency and cost checks.

The Witcher 3's guest VA reservation is not a physical RAM allocation; do not blindly apply Apple platform limits to the Android runtime. Batman requires explicit CPU-written texture visibility semantics rather than globally enabling expensive texture uploads. Storm 4's matched multi-site patch requires checking every fingerprint/helper, timing and input behavior before registration. No executable validation in this environment; test-only comparison commit b7ae762d remains pending Vulkan CI. Next: dispatch existing Android workflow for this branch, observe comparison red and fix with exact results, then complete package identity and remaining profile work. No performance branch merge.

### M3 — ordered FP32 inequality constant-folding correction

Observed RED: [46247059842](https://github.com/Ragnarok93/nx2androidX/actions/runs/46247059842), commit b7ae762d9cf239da8da4ce1529f2c82941a0663c, real-vulkan-raster job 141296464875. Focused command `NX2A_TEST_VULKAN=1 python3 -m unittest discover -s tests -p test_maxwell_comparison.py -v` ran 3 tests in 9.611s, failed with 34 subtest assertions, exit 1. All failures were cmp_5_0/cmp_5_1 (ordered NE, FTZ disabled/enabled), and the folded output alone was 0x3f800000 instead of 0. Example NaN/RZ tuple (0,1065353216,1065353216) expected (0,0,1065353216). Other comparison modes, dynamic and inverted outputs matched. Host/SPIR-V job passed; APK skipped after Vulkan gate failure. The existing CI run appeared after the test commit; this session did not invoke dispatch.

Minimal correction: FP32 CompareNotEqual constant folding explicitly excludes NaNs to match OpFOrdNotEqual. Integer inequality, FP64 lowering, directed rounding, FTZ, signed zero and all comparison emitters unchanged. Retain the exact failing regression and workflow without weakening assertions. GREEN pending the identical focused CI command on the new head, then both Vulkan jobs and Android suite/APK. No local .NET/Vulkan tooling; do not claim pass until CI evidence. Donor unordered-negation optimization remains a separate candidate after the fix is green. Inventory unchanged at 68 pending source IDs. No integration merge.

### M6a — donor profile batch 24; M1 multi-program and AOC dependency audit

Resume 3fdd460a2519130a848083153a2c03e6ed666a8d. Three complete uniquely sourced pinned directories from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, 12 blobs byte-verified using matching Git SHA on upload; preserved modes, no existing directory overwritten. 65 distinct donor IDs remain pending. Source status only; no Android registration or gameplay status promoted.

- 01003BC0000A0000 — Splatoon 2 5.5.2 (v3342336), tree a501908aa667e30a386fa40fd5c116eb4aafcad3. SZS shader/archive reader, 3328 MiB guest heap region, offline gameplay and Android memory behavior require validation.
- 0100E67012924000 — The Witcher 3: Wild Hunt 4.04b US (v262144), tree 392551f78fc4a6429c24ba47ab5a3209747c899c. BLOCKED for registration: depends on donor REDengine alias_only engine_patches.py (absent locally at resume); reconcile Android VA layout or equivalent fingerprinted rule, DLC and shader cache.
- 0100D2D0190A4000 — NARUTO X BORUTO Ultimate Ninja STORM CONNECTIONS 1.7.1 (v720896), tree 1f1d24884134903f768f0b979104ecb1c064ac7d. Fingerprint-gated MATCH_STUBS, nso_asm helpers, GLSLC capture, CRI CPK and stage-selection 30/60 FPS transitions require Android testing.

#### Multi-program implementation boundary (M1, source audit only)

- Current nx_extract Program.cs: Extract uses PickGame for separate sources; Merged uses app.TitleId in ContentOf for Program and Control, inventory checks program 0, and does not parse --program. ContentOf resolves CNMT-listed content IDs, NCA content type and header title; preserve uniqueness and no fallback to unrelated program. Do not replace it with donor's permissive renamed-content fallback. The pinned donor supports --app/--program and --list; its script discovers siblings and builds them independently, including base-only siblings, but its desktop host restart is not Android's process lifecycle.
- Current build_ipa_from_nsp.py: scan_nsps groups the application family and uses meta title IDs; extract_args has no program parameter, survey and extract cache paths are application/version only, .merged-selection holds just version. Port.inputs picks profiles.by_title(self.app) and work root from app, and Port.extract uses one g and one set of version directories. game.by_title matches title_id, not parent/index. Keep family app ID (update/DLC/save scope) distinct from program ID (profile, ExeFS/RomFS, shader and runtime identity). Add an explicit program inventory protocol derived from verified application/patch CNMT content entries + headers, not filename or ticket heuristics. Require exact app/selected version/program, reject ambiguous IDs and missing content; support base-only sibling where patch has no entry and update-added sibling only when verified self-contained. Add selection identity to extraction/cache, survey, profile resolution, previous companion matching, artifact manifests, and source provenance. Retain old single-program cache only when its identity is established; invalidate ambiguous legacy collection caches. Do not pass program IDs as DLC family IDs.
- Existing source profiles already provide a concrete fixture contract: Peace Walker Global v131072 (1.3.0) app 010099801C4FA000 programs 1=010099801C4FA001, distinct main build IDs 2db2a0871a5c5104952b87d44fde2015 / bca1a793e41a4836ef3c03286b18e816 and markers Data/sharedassets0.assets.resS / MLG/disc0_rel/SLOT.DAT. Child program_of and 74-byte launch_param exist. Super Mario 3D All-Stars v393216 includes launcher 010049900F546000 plus 010049900F546001/2 profiles. Use those to verify separate profile selection, source identity and shared saves without inventing game payloads.
- Current dm/host/hle_oe.c stubs ExecuteProgram (logs then returns), TryPopLaunchParameter (false) and GetPreviousProgramIndex (-1). Real collection support requires per-program runtime/artifact manifests plus Android-owned process handoff, one-shot bounded launch parameter, previous index, shared save root and safe renderer/audio/LSFG teardown before child boot. Keep guest-provided indices constrained to packaged verified program manifest; no arbitrary path or process execution. Prefer a fresh isolated runtime process rather than reusing guest globals, descriptor/pipeline state or temporal history. Return to launcher and lifecycle/resume tests required. Do not mark a launcher boot as collection support.
- AOC: both local and pinned donor Aoc require a matching Data/PublicData NCA and open strict RomFS; donor has no metadata-only ownership fallback to copy. Local extract_aoc publishes ownership via output directories only after extraction, with cache key including extractor source. Local survey text guesses 'licence only, no content' from package size (<1 MiB), which is not evidence of valid entitlement. Before changing entitlement semantics, inspect legitimate Portal Proficiency or Atelier Ryza 3 400/401 package representation, verify AddOnContent CNMT association, exact content IDs, all relevant NCA integrity and title rights, and distinguish valid empty RomFS from missing/invalid payload. Never manufacture DLC ownership from size, filename, ticket name or failed extraction. Add negative tests for wrong title, missing referenced data, malformed/truncated metadata, duplicate and invalid content. No package or runtime production changes in this checkpoint.

CI gate: latest branch workflow still 46247059842 (RED on b7ae762d); no run listed for ordered-NE fix 3fdd460a. Do not combine donor unordered-negation optimization with unverified correction. Fresh environment probe: git ls-remote returned exit 128 (DNS github.com), no dotnet/spirv-val/adb/gh on PATH. Connected GitHub actions expose reads/reruns but no new-run dispatch; rerunning RED would test the old SHA. Next concrete executable gate: manually dispatch Android app on this branch, capture focused comparison GREEN and full jobs, then implement M1 strict program inventory with tests. No performance branch merge.

### M1 — program inventory protocol and exact selection (host-tested foundation)

Resume 1f8edb2a10b2d6c875c1c25206428756e916ece1. Added porter/programs.py, isolated typed application/program/version/source identity and strict protocol parser, with tests/test_program_inventory.py. Wire format: program <application ID 16 uppercase hex> <numeric version> <program ID 16 uppercase hex> <base|patched|base-only|update-only>. Version zero denotes base selection under the existing merged-selection convention. Only complete snapshots are accepted: base launcher required, 0..255 program index, uint32 versions, unique rows, same application, all base siblings represented in each update, and source consistent with base membership. Explicit selection never falls back to program 0; update-only program extraction is refused until self-contained sections are proven. The module is intentionally not yet wired into the porter or extractor: no claim of verified package discovery or multi-program execution.

Executed locally on exact new files in /tmp/nx2a-programs-check (no repo checkout, minimal empty porter/__init__.py, no external imports): python3 -m unittest discover -s tests -p test_program_inventory.py -v. Initial baseline failed with missing API AttributeError (not behavioral RED). Final 3 tests passed, including 15 malformed/inconsistent input cases, base-only and update-only siblings, absent version/program rejection and single-program behavior. Local git hash-object: porter/programs.py 58a5125ddb74e350a38f51fc498a1721872e1892; tests/test_program_inventory.py d989ebe449f0a52792f2d971719a2a66848b0775; require same remote hashes before ref update. No native or APK tests executed.

Additional M1 audit finding: PatchMetadata in nxnative/dm/tools/nx_extract/Program.cs reads only 0x18 bytes and obtains ApplicationId from offset 0x10. PackagedContentMetaHeader is 0x20 bytes; 0x10 contains content/meta counts, not the parent application ID. PatchMetaExtendedHeader.ApplicationId is at absolute 0x20, extended header size at 0x0e. See https://switchbrew.org/wiki/CNMT (PackagedContentMetaHeader and PatchMetaExtendedHeader). This may reject otherwise valid standalone game updates in Port.select_game_update; add real byte fixture before correcting and verify patch CNMT bounds, header type/title and parent identity. Existing test coverage must not rely solely on mocked extractor logs. No correction yet.

Next: native explicit inventory mode based on verified CNMT content IDs, raw IdOffset at content-entry +0x37 (LibHac 0.19 may not expose it) and matching NCA header title. Preserve existing merged/extraction modes, support version-specific snapshots, reject missing/mismatched/duplicate rows, and test real/synthetic LibHac fixtures before connecting the parser. Add strict separate-source inventory and only then selected extraction/caches/profile/package/runtime. No integration merge. CI last listed 46247059842 on b7ae762d; ordered-NE fix still unverified. Fresh git ls-remote failed exit 128 DNS; dotnet, spirv-val, adb, gh absent. Inventory remains 65 pending IDs.

### M3 — verified ordered NE GREEN; scoped unordered comparison optimization

Observed GREEN on [46248378933](https://github.com/Ragnarok93/nx2androidX/actions/runs/46248378933), head a2edc164be7032c9819f876e0a7df1ba9e3e4bc4, real-vulkan-raster job 141300655338: translated 32 ok, 0 failed; identical test_maxwell_comparison.py command ran 3 tests in 8.153s, OK; no recurrence of the previous 34 failures. host-and-spirv job 141300655175 also passed; APK 141300927527 in progress at checkpoint. This verifies the ordered NE fix 3fdd460a on its descendant, not physical-device acceptance.

Backported the negated ordered comparison lowering from pinned seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, InstEmitFloatComparison.cs, restricted to FP32, including half comparisons lowered as FP32. LTU/LEU/GTU/NEU/GEU use the inverse ordered predicate; EQU/NUM/NAN remain unchanged. FP64 path, integer-bit FTZ, signed-zero and rounding code remain unchanged. Added structural OpIsNan exclusion on the five optimized modes to the existing actual SPIR-V/Vulkan readback test; the 32 modules and 1,632 output words still require exact results. This is a candidate optimization, no post-change CI yet; the structural assertion was not separately observed failing before commit. Do not claim runtime speedup or numerical parity of the candidate until CI, and add FP64/FSETP-specific coverage before broadening. Donor constant-NaN helper optimization deliberately excluded. Inventory 65 pending. No merge.

### M1 — standalone patch CNMT identity correction and binary fixtures

Fixed PatchMetadata's parent application offset: 0x20 (PatchMetaExtendedHeader), not 0x10 (content counts). Read the common and patch extended header without reusing stale bytes; reject short reads, insufficient declared extended header, out-of-bounds content/meta tables and extended data, mismatched NCA title, unrelated or unaligned application ID. Duplicate patch CNMT records now reject rather than collapse into a HashSet; combined base/update dumps remain rejected by this standalone path. Existing merged content selection and extraction untouched. Added synthetic byte fixtures exercising the production identity reader under the existing LibHac fixture boundary: one valid record with nonzero content counts and nine malformed cases. No fabricated game payload or keys. Native compilation/test execution pending .NET CI; no red-green cycle claimed for this correction. Full encrypted-package fixture and actual device game update still required. Inventory 65 pending; no merge.

### M1 — metadata-only native program discovery (single container)

Added nx_extract <keys> --program-meta <container>, reusing the strict metadata section reader and header-only NCZ support without opening program filesystems. Resolves each Program/Control entry by CNMT content ID, type, IdOffset and NCA header program title; rejects ambiguous content IDs/slots, missing references, truncated tables, duplicate patch versions and missing launcher. Produces complete version snapshots using the porter/programs.py protocol, including unchanged base-only and newly added update-only programs. Base version 0 is the existing logical selection convention. All metadata is checked before publishing any program row. No arbitrary filename fallback; no payload or self-contained patch verification claim. Existing --merged-meta and extraction remain unchanged, and the porter does not yet invoke the new command. Added synthetic raw CNMT + unencrypted NCA header fixture cases under the production boundary, including parsing output with the real Python inventory parser; two valid cases and eight negative cases. This native code and fixture await CI compilation and execution; full package fixtures and separate base/update discovery remain open. No runtime or profile registration changes; 65 pending donor IDs.

### M7 — repair profile architecture regression found by full Android CI

Run [46248378933](https://github.com/Ragnarok93/nx2androidX/actions/runs/46248378933) at a2edc164be7032c9819f876e0a7df1ba9e3e4bc4: both Vulkan jobs passed, including ordered comparison GREEN; Android APK job 141300927527 ran 1104 tests (1 failure, 11 skipped). Sole failure test_architecture.Architecture.test_rules: profiles hold data only (code only as patches.py), nxnative/dm/games/0100A0800E9C4000/histogram_37.py. This imported upstream file is actually an opt-in repair for different title 0100BFE00E9CA000, v327680, build 4ffb62f1cd9e17f87e4e019731bfb0c4. Moved the unchanged blob c74b5adf38ac311d0946156ee1e1878764e4c37a to docs/plans/upstream-reference/0100BFE00E9CA000/histogram_37.py, corrected the relative README link, annotated inventory without altering original donor metrics. It must not become an automatically discovered patches.py for the 4.04b profile. Architecture check remains unchanged. This is a deliberate reconciliation exception to complete donor-directory identity after import; remaining data preserved, no runtime registration or game-specific Android code. Full Android rerun pending; 65 pending donor IDs unchanged.

### M1 — explicit merged program extraction selection

Resume 30193de2e8cf6189b4b7cfadbd056dc5984d1e2f. Fresh CI logs: 46248827550 (96ab6088) ran 1106 tests, 1 failure, 11 skipped; 46249029881 (14a5f313) ran 1108 tests, 1 failure, 11 skipped. Both Android APK failures were the earlier histogram_37.py profile architecture violation, corrected at 30193de2. Both Vulkan jobs passed. The test totals increased by two for each new native fixture group with unchanged skips; non-verbose logs do not identify each passing/skipped case. No run for 30193de2 yet (the prior diff did not touch workflow paths).

Added opt-in nx_extract <keys> --merged <container> <out> --version <N> --program <16-digit program ID>. Refactored inventory to retain Program and Control NCA sets and share exact CNMT validation with selection. Base-only sibling gets its own base program/control; patched sibling gets its exact base/update/control; missing or unrelated program/version rejects; update-only still refuses until independently verified standalone sections. Control fallback is same-program base only, not launcher. Legacy extraction and inventory CLI remain unchanged. Selected extraction uses existing strict key and filesystem verification, and prints selected program identity before writing. Added existing synthetic LibHac fixture coverage for three positive selections, four negative selections and missing --version CLI validation; assertions target actual content IDs, not profile names. Native execution and full APK CI pending for this commit; no observed behavioral RED for new selection. Separate base/update container selection, actual encrypted-game extraction, program cache identities and porter invocation remain open. No runtime or profile registration change; 65 donor IDs pending.

### M6a — donor profile batch 25, overlapping-source reconciliation

Resume 00b6c89bf1206a2bc01b190e5f062f883a90c8b5. Reviewed three overlapping IDs at both pinned donors seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1 and igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc. Each pair's game.tsv is byte-identical (same modules/build IDs, package, markers and settings); directory trees differ in generated shader tables, README and PSO manifest. Chose a coherent seedds source for each, since the local shader splitter regenerates shader_map/facts/pairs and these are not manual override facts. Do not mix capture tables across donors without matching shader translation and pipeline-key ABI. Alternate rows marked alternate-reviewed (source selection only, not evidence of complete table parity). All 10 imported blobs have matching Git SHA and modes; no .py scripts in this batch, no existing directories overwritten, no Android registrations. 62 distinct pending source IDs.

- 01002CD00A51C000 — Baba Is You 1.0.12 (v786432); selected tree a5064b9e88c144ff74b753a3f62e9d183261503d, alternate 6b3564597f14a88ca4c8c8de45c254cee4f709b0. Source selection: seedds has two captured render pipeline seeds; alternate PSO manifest is empty. GLSLC Assets.dat reader and generated shader tables require Android recompilation checks.
- 0100E65002BB8000 — Stardew Valley 1.6.15.13 (v1310720); selected tree 010a84ba082570f46546629aeda0e4e398a78ac5, alternate a98c089c70d20b83ce4338d70312b430eefe. Source selection: same game.tsv and four seedds render seeds, alternate adds shader seeds and generated shader tables. MGFX v8 and LZ4 XNB decoder, XACT audio, guest heap and Android capture validation pending.
- 0100698009C6E000 — Blasphemous 1.0.8 (v524288); selected tree 9c8c3e6cfd1ea363c8c0c5399c42ddb7468fb0f5, alternate 751947883ca5d0eee282053d25e7ad2cfd8ded67. Source selection: same game.tsv and smoke.tsv, different PSO captures and alternate generated shader tables. Keep coherent seedds capture set; Unity asset/shader extraction, FMOD, movie module, near-zero depth and Vulkan validation pending.

Current CI 46249651064 on 00b6c89b is in progress. Both previously reported native groups had no new failures in full suite logs, but full Android gate remains pending after architecture correction. Source import alone is not a game port. No runtime merge.

### M1 — separate-container program inventory and selection

Resume ec1450ffa138cad4921a99c28d2b6e18f22ca678. Added explicit nx_extract <keys> --program-meta <base> <update|-> and --program-extract <base> <update|-> <out> --version <N> --program <ID>. Shared strict raw CNMT reader with merged path; separate containers retain distinct name-to-NCA maps and metadata provenance. External patch CNMT must be the single patch of the selected base application; reject embedded patches in the separate base, Application CNMTs in update, missing/wrong-source entries, duplicate external patch records. For explicit base-only separate use '-', and use merged mode for base with embedded patches. Same-program Control fallback and strict filesystem extraction preserved. Selected key preflight reports the source container. No filename fallback and no cross-source repair. Update-only remains blocked pending self-contained section verification. Added real production selection/inventory fixture tests for overlapping names across sources, missing update payload despite matching name in base, foreign parent, duplicate patch, combined base and update with Application, plus CLI missing program validation. These are synthetic raw CNMT and NCA header fixtures, not encrypted-package end-to-end tests; native execution pending CI and no observed behavioral RED. Porter invocation and program-specific cache identity still open. Previous Android run 46249651064 still in progress at initial check; 62 donor IDs pending. No Phase III runtime changes.

### M1/M7 — restored full CI baseline and program-specific porter command/cache contract

Run [46249651064](https://github.com/Ragnarok93/nx2androidX/actions/runs/46249651064) at 00b6c89bf1206a2bc01b190e5f062f883a90c8b5 completed SUCCESS on all three jobs. APK job 141305095772: Ran 1110 tests in 102.977s, OK (skipped=11); native link smoke Git 00b6c89b ELF 16f8e8ca7a461415; both Gradle builds successful; verified APK runtime source stamp 00b6c89bf1206a2bc01b190e5f062f883a90c8b5. This clears the profile architecture failure and establishes the merged-program selection baseline, not device acceptance. Separate-source implementation at 90b42480 has run 46250388576 pending.

Extended porter/programs.py with explicit native command builders, validated selection and source roles, dedicated application/program/version cache path, bounded 1 MiB streaming SHA-256 source fingerprint with observable mutation detection, content-addressed cache identity including source mode, roles, exact program/version/source classification and extractor digest, and exact native selection/title receipt verification. No stat-only or version-only reuse for this new namespace. Receipt requires successful native exit plus the existing output integrity/build checks at the integration point; callers must ensure actual input digests and publish only after verification. No full-file hashing added to existing single-program path. Potential large-file read overhead must be measured before default adoption; reuse digest within one operation, not across unverifiable source changes. Not yet connected to Port.inputs/extract or cache publication. Local exact files at /tmp/nx2a-programs-check, initial 3/3 tests green; four new test methods failed on absent APIs (not behavioral RED), then all seven tests passed in 0.015s using python3 -m unittest discover -s tests -p test_program_inventory.py -v. Blob hashes verified against git hash-object: source 953a6b5180393a1cd7d44733cb050750a5defa5b, tests af27bb2b2e94d6b85b66664743d70483c997ddcd. Next: integrate opt-in program discovery and selection with real Port stages and artifact identity, include recovery policy/cache schema, prior companion isolation and per-program build IDs; no runtime changes or donor imports this checkpoint. 62 IDs remain pending.

### M1 — opt-in production porter secondary-program path (candidate)

Resume 155891afe67d5059e1f6f5a1fdcc669e8fabe918. Added porter port <base/folder> --self-contained-apk -p v<N> --program <16-digit secondary program title> [--experimental]. Narrow initial scope: existing exact child profile with program_id/program_of and registered build, only one requested shader version, strict extraction, no game-update or custom package override, no inferred profile. Native inventory for merged uses embedded versions only; separate sources are selected by actual CNMT rather than filename, duplicates reject. Preserve self.app as application/DLC family, select child profile, isolate signing/package and output folder by program ID. Full source digests plus actual extractor-directory fingerprint scope the program work root; check source stat across inventory and extraction. No legacy companion/direct-RomFS reuse in explicit mode. New extraction path verifies exact native receipt, marker, AArch64 and registered build IDs before publishing a keyed stamp; wrong program never silently derives a launcher profile. Existing port stage order and single-program path preserved. Datapack records program identity, source classification and extraction key; this is an isolated standalone experimental program, not a collection APK, shared save implementation, launch-parameter transport or runtime switching. Update-only remains restricted. Existing engine/DLC behavior not broadened. Added two porter regression methods with synthetic profiles/NSO payload and mocked extractor process boundary: exact version/child selection, workspace/package isolation, content receipt/build verification and stale extraction preservation. No local full repository/toolchain; tests await CI and no observed red-green cycle claimed. Prior separate-container run 46250388576 and porter contract run 46250765597 were still running at last check. 62 donor IDs pending; no Phase III merge.

### M1/M7 — separate-container CI GREEN and explicit-port review follow-up

Run [46250388576](https://github.com/Ragnarok93/nx2androidX/actions/runs/46250388576) at 90b424803583876554cf7f1e18d881e38f4acf95 completed SUCCESS on all jobs. APK job 141307433723: 1112 tests in 86.340s, OK (skipped=11), native ELF fb682c16756a09c2, both Gradle builds successful, APK source stamp matches tested Git. This verifies separate-container fixture integration, not real encrypted dump or device acceptance.

Static review of f4f89f76 found that the existing experimental-profile path could invoke the legacy program-0 merged inventory after successful explicit child inventory. Suppressed that redundant legacy probe for explicit selection; recheck child identity and shader version after experimental profile copy; replace rather than overlay the cached extractor directory, and verify the copied tool digest; missing source after discovery raises a user-facing BuildError. These follow-ups need CI together with the production integration. No test result claimed for f4f89f76 or the follow-up. Existing default single-program path unchanged. No donor import, 62 pending.

### M1/M7 — update-added program candidate and guarded self-containment backport

Run [46251496459](https://github.com/Ragnarok93/nx2androidX/actions/runs/46251496459) at 56c184794145c2447d22eec582df06597e05d4fd SUCCESS all three jobs. APK job 141310921850: Ran 1118 tests in 87.497s, OK (skipped=11), ELF 78485c5725dd7d08, both Gradle builds successful, verified APK source stamp 56c184794145c2447d22eec582df06597e05d4fd. Runs 46250765597 and 46251310505 also SUCCESS. This confirms host/CI integration, not physical game execution.

Backported donor seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1 SelfContainedSection to explicit merged/separate program selection only. CNMT inventory returns an update-only candidate; null base does not prove independence. Key preflight uses the actual update source before checking section headers; require code, reject sparse layers and recovery overrides, inspect all BKTR relocation entries for StorageIndex 1, bounded 256-entry batches with ordering/progress checks. Only after that proof may the update be passed as both arguments to LibHac Open*WithPatch; existing strict filesystem extraction remains the final integrity gate. Python accepts the candidate but requires the exact native self-contained proof plus title/version receipt before cache publication. Old legacy extraction unchanged. Existing negative header-only fixture retained at proof boundary; added selection-only positive candidate, recovery rejection and Python missing/duplicate/wrong proof tests. Native positive encrypted/self-contained BKTR fixture and real game acceptance are still missing; candidate proof implementation awaits CI. No behavioral RED observed for new feature, no claim of working update-added game. No merge or Android runtime changes; 62 profiles pending.

### M6 — donor profile batch 26

Resume 62601d3a0aa345d1e0f4bd19810bb3d15758157a. Imported two complete source-only profiles from seedds/nxnative pinned 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1. All six Git blobs match the donor byte-for-byte. Large PSO manifests (>1 MiB) returned empty through the contents endpoint; retrieved the exact Git blob text instead and verified the resulting blob SHA before committing. No existing profile replaced; no executable scripts imported. 60 distinct pending source IDs.

- 0100CF5010FEC000 — Bayonetta Origins: Cereza and the Lost Demon 1.0.0 (v0), tree 1e98375f03e23d32003fd187afc74a9f7a421c28. PlatinumGames PKZ/pg_shader extraction, Bink2 playback, Wwise, depth_mode zero, 30fps source pacing and Vulkan pipeline-key compatibility require Android checks. No donor patch or Android registration.
- 01003DC0144B6000 — Outer Wilds 1.1.15.1027 (v327680), tree 96e6ed9d1172e6cc64d034e6daacf4f4ebe83967. Unity 2019.4.40f1 asset/shader extraction, NintendoSDK_movie, 4.875 GiB guest alias (not physical RAM), 60fps limiter and zero-depth mode require Android runtime/memory validation. No donor patch or Android registration.

New update-only program gate awaits CI. No profile registration, recompile, device test or Phase III merge claimed.

### M1 — collection packaging schema and roster contract (host-tested)

Resume 457b42af531b41135f033d9920b382927d794b98. Update-only run 46288294930 both Vulkan jobs green, Android test step in progress at last check. Added porter/collection.py and tests/test_collection.py. Exact parent programs declaration (index=title ID) and one verified CNMT version snapshot must agree, including launcher and every sibling; missing, extra, duplicate or unrelated programs refuse collection assembly. Manifest schema 1 fixes entry program 0, application-owned save root "save", per-program root programs/<16 uppercase hex>, and player-ABI host/libdmplay.so, nx2a-data.json, extraction key and profile_h. Requires every product's program_identity, source, version, player API revision, profile hash and unique extraction key, rejects external RomFS and standalone libdmhost.so. Deterministic order, no supplied paths accepted. This is a metadata contract, not a file integrity check or APK writer; the caller must verify and stage actual assets before publication.

Local isolated exact source/tests in /tmp/nx2a-collection-check with empty porter/__init__.py; git ls-remote failed DNS and no dotnet. Initial test on empty module stub failed assertion "collection planner is missing" (not a behavioral old-implementation RED); same focused test then passed. python3 -m unittest discover -s tests -p test_collection.py -v: 3 tests in 0.001s, OK, including 21 negative subcases/inputs and deterministic order. Source/test blob hashes 824fe77d1d09d0134aa5026bbf52c97d256b82bd and f3a0b6db54167d2a0c65f9089126ff8ba4b590e5 checked before publication. No claim of native or runtime acceptance.

Integration sequence: (1) allow explicit program-0 selection and build a verified player-ABI product for each roster member, without standalone APKs; verify parent/child profiles and each exact executable/build/shader version, pin source provenance for all children. (2) Stage complete independent per-program modules/RomFS/shaders/env/host in unpublished collection root, shared saves and legitimately verified DLC/system data as applicable, no external paths; verify payloads before writing manifest and atomically publish. Account for APK ZIP budget and 8 GB device storage, avoid holding sibling data in memory. (3) Android-owned switch controller, validate manifest and index, bounded one-shot parameter bytes, previous program index, process teardown (GPU/LSFG/audio), restart isolated program host, shared saves, failure rollback to launcher. No guest-controlled paths or command execution. (4) actual Peace Walker launch/return, FFR regression, Adreno and Xclipse acceptance. Current hle_oe.c ExecuteProgram remains logged stub, previous index -1, launch parameter absent. Existing standalone and Phase III code unchanged; 60 donor IDs pending. No merge.

### M1 — production collection-product mode (candidate)

Resume 5bdad0628bec39df13b07cb6ea60b7f107932317. Added opt-in porter port <game> --collection-product --program <ID> -p v<N> [--experimental]. It stages an intermediate relocatable player-ABI data pack, not an installable collection APK. Explicit program 0 is allowed only in this mode; child and parent identities and version are checked, and collection.plan rejects any profile roster differing from verified CNMT. Every program uses the existing exact extraction and build-ID checks, isolated content-keyed workspace, and shared application package identity (no signing/install). Host uses --play / libdmplay.so in a separate host-collection build directory; pack stays private in android/collection-product, retains actual RomFS assets rather than external app-mode path, embeds player host/driver/font assets, and skips APK generation. Existing default and isolated standalone modes unchanged. Added fixture-based porter test for actual program-0 preflight, --play host command, separate data root and no APK. Test execution pending full CI; local checkout/.NET unavailable and no behavioral RED observed. Cross-program common source-set digest, complete payload staging/verification, collection APK assembly, runtime switching and shared saves remain outstanding. No usable collection APK claimed. Update-only Android CI tests and native smoke passed, signed build still running at last check. 60 donor IDs pending; no Phase III runtime changes.

### M7 — collection host ABI regression test repair

Resume 1cb7747f70c17924b5314b27d10a931dcb6521d6 (two commits ahead of 457b42af, none behind). Update-only extraction run [46288294930](https://github.com/Ragnarok93/nx2androidX/actions/runs/46288294930) and collection contract run [46288873460](https://github.com/Ragnarok93/nx2androidX/actions/runs/46288873460) completed successfully. Latest [46289125596](https://github.com/Ragnarok93/nx2androidX/actions/runs/46289125596) passed both Vulkan jobs, APK job 141428829166 failed in unit tests: Ran 1123 tests in 89.516s, failures=1, skipped=11. Sole failure NativeHostHapticsAbiTests.test_phone_export_still_builds_and_links_standalone_native_library: stale assertion on source spelling of self.so = out / ('libdmplay.so' if self.o.app else 'libdmhost.so'). Production now uses play = self.o.app or product, preserving default standalone --lib and adding --play for collection products. Replaced brittle assertion with actual Port.host invocation in three modes, simulating only NDK process output and progress/loader availability; asserts exact mutually exclusive ABI switch, resulting library, isolated host directory and compiled profile hash. Existing native linker and haptics checks unchanged. No runtime code changed. Full rerun pending; no claim that revised test executed locally. 60 donor IDs pending.

### M1 — common collection source provenance (host-tested contract)

Resume aec50a2813c79b6c94816258758a4abe6cb767ed. Previously collection.manifest accepted products built from different same-version packages so long as individual program IDs, profiles and extraction keys matched. Added required common source_set_key to collection products and aggregate manifest: SHA-256 over application, exact version, merged/separate role, exact base/update package SHA-256 and extractor fingerprint. Compute from already verified input digests in Port.prepare_explicit_program, no additional full-package read; pack product carries it in program_identity. Manifest refuses missing/malformed/mixed keys and a package other than the shared application package. Old intermediate collection products require regeneration; standalone/player paths unchanged. This key covers base/update provenance, not independent DLC/system content, runtime build identity or payload verification; those remain assembly gates. Do not treat a claimed key in an untrusted manifest as integrity proof.

Local isolated copy of exact donor-sync files at /tmp/nx2a-collection31 (original git blob hashes 824fe77d1d09d0134aa5026bbf52c97d256b82bd and f3a0b6db54167d2a0c65f9089126ff8ba4b590e5). Command python3 -m unittest discover -s tests -p test_collection.py -v: original 3 passed; RED new mixed-source test failed with AssertionError: ValueError not raised (4 tests, 1 failure, exit 1). GREEN after correction plus digest role tests: 5 tests in 0.001s OK. Exact tested source/test blobs ee318b39c40afbe6b1c7413743c35c5f899f1a5f and b11e768c45132838bf7471a3b20945fd2f3fa2e0; require matching remote hashes. Pipeline wiring and full ABI test require CI. Next: verified payload assembly including common DLC/system data, actual host/profile identity and safe atomic publication; Android switch transport and APK assembly after that. No device or real encrypted package test. 60 donor IDs remain, no merge.

### M7 — correct remote ABI test serialization defect

Run [46290398435](https://github.com/Ragnarok93/nx2androidX/actions/runs/46290398435) at aec50a28 passed both Vulkan jobs but APK job 141432889646 failed to import test_native_host_haptics_abi: SyntaxError unterminated string literal line 80; 1121 tests, 1 error, 11 skips. Root cause: the remote edit used a JS string replacement containing dollar-sign/single-quote replacement syntax, expanding the original file suffix inside the regex. Reconstructed the exact intended final assertion and module tail by concatenation; no host production change and no relaxed assertion. New CI required; d1773c1c inherits the same malformed test.

### M1 — sealed collection products and independent payload assembly

Resume 30eaaec63df6632f1d86545a7c71ff9a6344760f. New porter/collection_payload.py seals completed trusted collection products with SHA-256 and byte size for every regular file, and production Port.data seals only the opt-in collection-product path before reporting success. Requires player ELF64 little-endian AArch64 shared-library header, main rewrite and fixup files, rewrite source stamp, environment and nonempty shader bundle except OpenGL ES; rejects external RomFS and DLC/system content list mismatches. This is a structural check and receipt over actual bytes, not ELF link validation, full module ABI verification, or an entitlement proof. Empty DLC without actual files remains unsupported, not synthesized.

Assemble(plan, inputs, player_api_revision, destination) requires exact planned roster and source-set/manifest identity, validates file inventories and streams bytes in 1 MiB blocks into a new private staging tree, verifies receipt hashes (including same-size corruption), checks identical DLC trees across programs and rejects conflicting overlapping system-data files, then publishes nx2a-collection.json with per-program payload keys by same-parent rename. File symlink targets from trusted private staging are materialized, directory links rejected; source files remain independent of the output. No existing destination replacement, no import of save/saves/temp directories. Exception cleanup removes partial tree; process termination can leave unpublished partials. No CLI assembler or APK generation yet: caller must supply a trusted verified plan, products and controlled destination. This deliberately uses full copies and two streaming reads (seal and assembly); measure storage and add free-space preflight and a safe deduplication/streaming ZIP strategy before phone-wide use. Receipts are not authentication or a sandbox for untrusted third-party pack paths. Runtime source/ELF build identity, relocatable environment handling, shared save routing and Android process switch remain separate gates.

Local /tmp/nx2a-collection32, exact existing collection module/test hashes ee318b39c40afbe6b1c7413743c35c5f899f1a5f and b11e768c45132838bf7471a3b20945fd2f3fa2e0. Initial empty-module test: one assertion failure and four missing-API errors; not behavioral RED. Final python3 -m unittest discover -s tests -p 'test_collection*.py' -v: 10 tests, 0 failures, 0 skips, 0.062s. Includes successful assembly, source independence, overwrite refusal, corruption, missing and added file, mixed DLC, bad ELF and file/directory symlink cases. New exact tested blobs 65d24efdddfd99c3fb4eb9b5d80a9defc4a181fc and 3ed9dc5dffaaa02273f8e3ce7219fe467e290989. Pipeline seal integration not locally exercised; full CI pending. git ls-remote failed DNS (128), no dotnet. 60 donor IDs pending, no Phase III changes.

### M7 — restore complete porter test module after serialization defect

Run [46291006989](https://github.com/Ragnarok93/nx2androidX/actions/runs/46291006989) at 30eaaec6 passed both Vulkan jobs; Android job 141434797023 reported 1032 tests, 1 import error, 11 skips. The ABI test syntax correction removed its import error, but test_porter.py line 553 had the same JS replacement-token corruption from d1773c1c: the suffix was inserted inside the new source-set regex, duplicating 926 lines. Verified pre-change file at aec50a28 (blob 9fd14e5aaefd03f03f5b59d430bdf1cdec48b834) and current corrupted blob 062a1adae3c410147f2ef53ed08cff2cdac7095d; no intervening intended edits to this file. Restored the pre-change content and inserted exactly one assertion using a replacement callback. Original tests retained; no production change. Full Android rerun required. Do not interpret the reduced test count as a passing suite. Future remote text replacements must use callback or slicing, then verify full content and Python syntax where available.

### M1 — storage-budgeted collection assembly and direct inner ZIP export

Resume 196dc1cdfdb21baf9d7c49e9c6ac15c4f0b572ee. Existing 10 collection tests passed on exact local blobs. Refactored inspection of sealed inventories and collection identities ahead of payload writes; verifies actual file sizes, roster, host headers and DLC/system-data agreement before allocating the output tree. Directory assembler refuses insufficient reported free space using payload bytes, receipt/manifest bytes and a conservative metadata allowance; this is not a quota guarantee. Both paths continue streaming actual payload SHA-256 checks.

Added write_archive(plan, inputs, player_api_revision, destination, byte_limit) to stream the verified inner ZIP directly from sealed product roots in 1 MiB chunks. No additional uncompressed collection directory is created; archive metadata and content equal the tree export. Budget writer caps all archive writes (including central directory) at min(caller asset limit, reported free space minus 1 MiB), and partial archive is removed on failure. Uses DEFLATE level 1 and inner ZIP64 as appropriate; outer classic APK asset budget must come from eventual APK packager. Destination publication uses existing controlled-parent rename policy; no existing output replacement, not a concurrent-writer guarantee. No runtime changes, no public CLI or signed APK yet, no cross-program deduplication or maximum-compression retry. Android ZIP reader and actual large-file/resource behavior require integration/device tests.

Local /tmp/nx2a-collection33; exact original blobs verified. RED: python3 -m unittest discover -s tests -p 'test_collection*.py' -v, 13 tests, 3 failures; insufficient-space test failed with OSError not raised (behavioral RED), two new archive tests failed on missing API (not behavioral RED). GREEN same command: 13/13, no failures/skips, 0.066s, direct ZIP entry names and bytes match independent directory assembly, output budget and same-size tamper reject with no publication, storage failure occurs before payload copy. Exact local hashes 4495bf4b4f5954cd236d872fd51adc1ec6506bcb and 2f7d440cc070543f9d366d52ca7c0c7b75c6a64e. Full CI pending. Next: runtime source identity and collection APK shell with Android-owned launch/handoff and shared save routing, then build/validate real collection APK; separately continue remaining 60 donor IDs and entitlement/engine dependencies. No merge.

### M1/M7 — compiled runtime identity gate for collection assembly

Resume 5f8508b6204dcea6b1e89abc9e60549c8c5fccff. Native collection validation previously checked only ELF header and claimed profile/API metadata. Added porter/runtime_identity.py reading actual ELF64 AArch64 shared-object mapped readable PT_LOAD segments, mapped GNU build-ID note (bounded note read), compiled source commit and program/profile markers in bounded 1 MiB blocks. Build.py supplies generated game_profile.h SHA-256 and title ID to host/main.c compilation, includes flags in object dependency identity. Existing runtime Git/build-ID log text unchanged; added one profile/program identity diagnostic at boot, no rendering, pacing or gameplay code change. The source commit is embedded in the existing format string; invalid/unavailable/modified source or missing/ambiguous markers refuse collection sealing. Require compiled program ID and profile SHA match pack manifest and all collection members share one source commit. Manifest records common runtime_source_commit plus each actual ELF build ID, program and profile identity; payload hashes continue binding actual bytes. Old player products require rebuilding. This verifies build provenance, not trust/authentication or full ABI/Android-profile/toolchain parity; no claim of same feature flags across hosts yet. CI smoke now runs the same reader against its actual NDK libdmplay.so and checks independently extracted readelf build ID, compiled source SHA, program and generated profile header hash.

Local isolated /tmp/nx2a-collection34 baseline exact four prior blobs: 13/13 focused tests. RED python3 -m unittest discover -s tests -p 'test_collection*.py' -v: 16 tests, 7 failures (missing aggregate runtime commit, mixed source accepted, 5 wrong/missing identity cases accepted). GREEN same command after implementation/refinement: 16 tests, 0 failures/skips, 0.081s. Independently linked a tiny actual AArch64 shared ELF with clang --target=aarch64-linux-gnu -fuse-ld=lld -nostdlib -shared -Wl,--build-id; reader returned the same build ID cb67e99bef19bea856b01462be9696e50b2adb4f as readelf -n, plus exact compiled strings. This is not an Android NDK game host build. Exact tested blobs runtime_identity.py d3f2a00631c20443fc08ba8f60050cb9f3fd3302, collection_payload.py f580fc176b8177eb487bb154b510d3a260870fd6, test_collection_payload.py 66f65daf9eaff65bf00bd39a4264b3b742d4b56f. Require matching uploaded hashes. Native compiler/CI integration pending; no local repository checkout (git ls-remote DNS exit 128). Prior runs 46291509083 and 46291609297 both still in progress at check, Vulkan jobs for 46291509083 passed. Next: verify CI, then Android collection APK bootstrap and switching, common save/launch handoff, Android config/runtime feature consistency, real package/device acceptance. 60 donor IDs pending; no merge.

### M1/M7 — Android collection receiving boundary and restored baseline

Resume d858779fcdfef7676f46510e337c0da8dd6c23fe. Run [46291609297](https://github.com/Ragnarok93/nx2androidX/actions/runs/46291609297) at 5f8508b6204dcea6b1e89abc9e60549c8c5fccff SUCCESS all three jobs, APK job 141436666398 Ran 1133 tests in 124.623s, OK (skipped=11); native ELF 66396d01ba14ee6f, both Gradle builds successful, embedded source stamp matched. Prior 46291509083 also SUCCESS. Runtime identity run 46292263496 still in progress at initial check.

Audited standalone GameActivity/BootstrapActivity and mkapk.py (NativeActivity ABI), existing Kotlin GameActivity and jni_android.c (player ABI, one runtime per process), front_player.c (thread startup and save/temp roots), hle_oe.c and pinned donor. Do not load multiple libdmplay.so in a live process or copy donor execve/file-path environment transport. Current standalone archive bootstrap expects root nx2a-data.json, collection archive instead has nx2a-collection.json. Full APK shell and Android coordinator are separate required work.

Implemented Android-only collection_launch.c/.h receive-side context with a startup-only freeze, exact compiled program/family validation, previous index range and bounded 4096-byte copy (internal policy, not a verified guest SDK maximum), mutex-protected one-shot read, refusal to consume on null/short destination, clearing stored bytes after success. JNI Native.collectionPrepare exposes explicit typed application/program IDs and byte array before Native.start; freeze at front_player host_start_common before setup. HLE TryPopLaunchParameter and GetPreviousProgramIndex use this state on Android; normal unconfigured path returns no parameter and -1 as before, other platforms unchanged. No arbitrary file path or environment-based injection, no fabricated profile launch bytes. ExecuteProgram remains unimplemented for collection switching; no caller invokes new optional JNI entry yet. Do not bump required player API revision until a collection runtime actually requires this interface. Trusted Android coordinator must validate previous/target roster membership and confirm prior process exit; native checks range/family only. Shared saves, sender transport, non-returning accepted ExecuteProgram, graceful Vulkan/LSFG/audio teardown and fresh-process launch remain outstanding. No claim of a working collection APK.

Local /tmp/nx2a-launch35: python3 -m unittest discover -s tests -p test_collection_launch.py -v, initial missing API compilation error (not behavioral RED); final 1 test, three independent process scenarios, 16 concurrent pop callers, 0 failures/skips in 0.097s. C11 -Wall -Wextra -Werror -pthread. Tests exercise unconfigured startup, invalid IDs/indices/payload, empty transfer, caller-buffer isolation, late/duplicate prepare, short/null read preservation and exactly one successful concurrent pop. Exact tested blobs header 5a021460ad4a0ed68b3bd1af7aad63969bbc3fd6, C 1144db7daeacd26ffdf7de5dcc5b6711d7d0a2c5, test c581656635217ba066a6d11e35e770c7fd24f657. Native HLE/JNI/NDK and Kotlin integration await CI. Next: actual Android coordinator and shell/verified collection bootstrap, sender and lifecycle acknowledgement, shared save routing; then physical collection validation. 60 donor IDs pending, no Phase III merge.

### M1 — owner-side collection switch admission and process-exit policy

Resume d01a909c5011a030562ff250e7d7b5326990c844; previous receive-side run 46293353088 has both Vulkan jobs green, Android job 141442019346 still in progress at check. Added platform-independent Java CollectionSwitch in the standalone launcher source package org.nx2a. The owner creates a single outstanding launch permit, derives target program identity from the verified application and index roster, validates the current launch/worker identity, bounds/copies parameters, and admits only one request. The next permit is issued only after matching teardown acknowledgement AND a matching process-death event. Death without acknowledged teardown clears pending state and ends the session, stale and duplicate events cannot trigger a launch. No timer or activity lifecycle event counts as death. The class does not itself observe process death or authenticate a remote worker: the Android adapter must bind a non-exported worker, register Binder death before allowing guest startup, associate callbacks with the specific launch/worker, and only invoke died from trusted death observation; startup failure/timeout/recovery still need explicit adapter policy. This Java class is not yet connected to Activity, manifest, sender HLE or JNI. No switching enabled. Existing single-program/native rendering paths unchanged.

Local /tmp/nx2a-switch36: python3 -m unittest discover -s tests -p test_collection_switch.py -v. RED with deliberately empty compiling API skeleton: JVM AssertionError initial launcher, subprocess exit 1 (unittest error because harness propagated external process failure). GREEN same command: 1 test OK, 0.644s; javac -Xlint:all -Werror, 12 concurrent requests, one admitted, exact binary parameter copies, roster validation, acknowledgement alone insufficient, wrong/stale/duplicate death ignored, retired worker rejected, unacknowledged exit and normal exit do not relaunch. Exact tested source b850dbe60f4affa7c4316de1bc6b2140169574ff, test f952d95dfe22848215d8e64f1c8d6b56debdaa1b. Full CI pending. Skill's supplementary writing-good-tests.md unavailable. Next: actual Binder transport with confirmed process death, worker bootstrap, native sender/teardown acknowledgment, shared save routing and self-contained APK integration. 60 donor IDs pending; no Phase III integration.

### M1 — Binder owner adapter and confirmed process-death boundary

Resume 8e8dfdf0effa9351adecb8594c78b9e3ced30c1c. Run 46293353088: host/SPIR-V and real Vulkan passed, APK in progress at first check; 46293803949 also in progress. Added CollectionBinderOwner to standalone org.nx2a Java sources, using actual android.os.IBinder.linkToDeath before worker admission, rejecting local Binder/self PID, matching synchronous Binder calling UID/PID and launch permit for switch/ack callbacks. Only the captured death recipient can forward the matching dead worker to CollectionSwitch; does not count timer, Activity destruction, ServiceConnection disconnection or guest message as death. Link failure/death during registration terminates that startup permit; cancellation of unattached startup refuses late attachment without permitting another launch. Emits next permit outside lock; lifecycle owner must dispatch to its own thread and validate permit when attaching. No exported service or actual worker binding added: a future private ServiceConnection/registration transaction must provide the authenticated remote Binder/PID pair, and handle launch/timeout/process cleanup; the adapter assumes that trusted binding and does not itself authenticate registration. Same-UID app code is not an adversarial security boundary. Native quiescence proof and sender still absent; guest switching remains disabled.

Local /tmp/nx2a-switch37, verified previous exact policy/test blobs. RED: python3 -m unittest discover -s tests -p 'test_collection_binder_owner.py' -v, compiling placeholder API, Java AssertionError initial permit, exit 1. GREEN: python3 -m unittest discover -s tests -p 'test_collection*.py' -v (isolated directory has only the two switch/binder tests), 2 tests OK in 1.681s, javac -Xlint:all -Werror. Simulated android.os boundary only, actual production adapter/policy exercised: wrong caller UID/PID, local worker, live-binder spurious notification, matching acknowledged death, duplicate/stale callback, unacknowledged death, link failure, death during link and late attachment after cancel. No actual Android Binder IPC test; no Android SDK in local container. Exact tested blobs 4fe2ed8207593635745918b848ef0449b1cfc542 and ccb3255a13a6748275a54e032445a5a209f18570. Supplementary writing-good-tests.md missing. Next: private worker registration/service and actual startup bridge, sender and renderer/audio teardown proof, shared save routing, collection bootstrap/packager. 60 donor IDs remain, no Phase III merge.

### Scope-correction checkpoint — export-only public port interface

Resume d25456ee105162638c4735b37a8a68d166544ff8. User explicitly corrected trajectory: builder exports independently runnable game APKs, not in-app playback. Public CLI now defaults to self-contained APK (explicit --game-apk still exports standalone APK + companion data); --app removed, cmd_port always passes app=False. Hidden --collection-product remains an internal intermediate build artifact for future standalone collection export; it does not generate a runnable APK or enable playback. Existing internal Options(app=True) and inherited player code remain for compatibility/maintenance, not new functionality. Android PortRunner.kt explicitly passes --game-apk for large-game exports and is unchanged. Removed the unused builder Native.collectionPrepare declaration and matching JNI method introduced at d01a909c; native startup-only context and standalone org.nx2a policy classes retained dormant for future exported collection work. No changes to native rendering/reconstruction/LSFG/pacing. AGENTS and architecture document export-only boundary and priority. No broad rollback or deletion of inherited player infrastructure; later audit legacy CLI/GUI callers before removing internal modes. Existing 60 pending donor IDs include 23 nonstandard-ID review candidates; no profile status promoted.

Local isolated argparse mode-block test copied from actual prior CLI source (not full parser/module): python3 -m unittest -v test_mode, RED 5 tests, 4 failures (in-app default, explicit embedded flag app state, accepted --app, visible staging flag); GREEN 5/5. Production test_porter now exercises real full parser with default/explicit modes, incompatible flags and hidden staging help. Full CI pending; not a full production RED/GREEN execution. git ls-remote DNS failure, no full checkout. Previous receiver and switch owner runs 46293353088, 46293803949 SUCCESS; binder 46294385971 still running at initial check. Next: pinned direct upstream SPIR-V passes spv_half.py, spv_precise.py, spv_texture_offsets.py and their tests/ordering/cache identity; selectively backport compatible code, not player functionality. Reconcile exact existing profiles and remaining standard-ID donor profiles; no Phase III integration until gates.

### M3 — exact half packing, export-only trajectory

Resume f3578bbb45ea63d3bc0be68c8fd91acfb6ad3089. Backport pinned direct upstream zFitness/nx2androidX 7e1ea3efa76508c88753325e7e05065c81f8578b spv_half.py byte-for-byte (blob 217aee9a138e58b42aa32eebc360cf5c22a2d357). Existing local spv_builder.py and spv_module.py match donor-required dependencies; integer-only binary16 pack with round-to-nearest-even, sign, subnormal/overflow and canonical NaN semantics. Only the Android shader exporter runs the pass, before profile SPIR-V patches, matching upstream order for this pass. Preserve original translated bytes for comparison, existing binding/reflection/resolution metadata checks, bounded parallel finalization and disk-backed DMSV writing. No changes to shader-key computation or runtime graphics/pacing. Include helper in cache-input regression, so stale shader artifacts cannot silently bypass lowering. Unknown signature/required patch failure remains explicit omission/error, never silent output. Other donor passes spv_precise and spv_texture_offsets not integrated yet; audit their cost and edge cases separately.

Local /tmp/nx2a-half38: exact dependency blobs 47b770255488615a018b20250063c396f3126ef3 and 7d78b036968dc6372343fd7a418da0c3948e656f. Isolated test python3 -m unittest discover -s tests -p test_spv_half.py -v: identity stand-in RED (2 structural failures, GPU skipped); actual donor helper GREEN (2 pass, 1 GPU skip). Not a full production exporter red-green cycle. Source and test exact local hashes 217aee9a138e58b42aa32eebc360cf5c22a2d357, 0ea61ff6350efaf9dae3a27e7e8829557906ebce. CI real-Vulkan job adds numerical regression with 558 rows / 1674 packed words, glslc, spirv-val, existing readback harness, independent Python half rounding/canonical NaN oracle. Local environment lacks glslc/spirv-val/Vulkan headers; GPU and actual pipeline tests pending CI. Scope correction run 46295446528 in progress; preceding Binder checkpoint 46294385971 passed all jobs. No further player work or new profile imports. 60 pending IDs, including 23 nonstandard-ID review candidates. Next: verify CI and backport precision/texture-offset lowering or other compatible recompiler changes; prioritize legitimate DLC and remaining eligible profiles.

### M3 — numeric min/max and saturation precision (export-only)

Resume 9aba1fecb70ac80ab7c404262899e1f6e732038b. Run [46295846369](https://github.com/Ragnarok93/nx2androidX/actions/runs/46295846369) real-Vulkan job 141449516899: test_spv_half.py Ran 3 tests in 0.217s OK, including all 1674 numerical packed results and structural SPIR-V validation. Both Vulkan jobs passed; Android jobs for 46295446528 and 46295846369 pending at initial check.

Backport pinned zFitness/nx2androidX 7e1ea3efa76508c88753325e7e05065c81f8578b spv_precise.py byte-identical b6bb9a0856dd26712aca2bc0d61338c6168bc699, using existing identical spv_builder and spv_module dependencies. Converts GLSL FMin/FMax/FClamp to numeric operations with NaN guards, including signaling NaN handling; known numeric constants avoid guards, dynamic clamp is two guarded numeric operations. Invoke after spv_half, before required profile patches, matching donor order (texture offset pass not yet integrated). Preserve reflection, resolution metadata, bounded per-module finalization and source shader keys. Cache dependency test requires new helper. No native runtime/player changes.

Local /tmp/nx2a-precise39 exact dependency and source hashes, python3 -m unittest discover -s tests -p test_spv_precise.py -v: identity stand-in RED (1 failure, 1 pass, 1 GPU skip, assertion 15 not greater than 15); actual donor helper GREEN (2 pass, 1 GPU skip), test blob 57277f3597f01b2a1abbbddfb041f6b06884a121. Structural test verifies original result IDs, numeric opcodes, guard count, idempotence and untouched unaffected modules; no local spirv-val/glslc/Vulkan dev headers. Added CI numerical test for scalar min/max, scalar/vector saturation and dynamic clamp with ordered numeric or NaN bounds, both NaN result classification and signed-zero numeric equivalence (not exact payload or zero-sign guarantee). GPU/Android results pending, no full production red-green claimed. Next audit texture-offset lowering (especially implicit-derivative expansion and resource budgets), then remaining recompiler/engine/archive dependencies and profile imports. 60 donor IDs pending. No further player development or Phase III merge.

### M7 — exporter orchestration fixture dependency repair

Run [46295446528](https://github.com/Ragnarok93/nx2androidX/actions/runs/46295446528) at f3578bbb completed SUCCESS all jobs. Run [46295846369](https://github.com/Ragnarok93/nx2androidX/actions/runs/46295846369) at 9aba1fec: both Vulkan jobs SUCCESS (including real half-pack readback), Android job 141449967631 failed with 17 assertions in test_shader_export_checks.ExportChecks, 1142 tests in 134.731s, 12 skipped. Exact cause recorded in report assertions: name 'spv_half' is not defined. The fixture extracts only the main() AST and supplies a manually constructed globals dictionary rather than importing shader_vk.py (which parses argv). Therefore top-level imports were absent from the fixture's globals even though production exporter imports them. Supply actual spv_half and spv_precise modules to the AST harness, not mock functions. No test assertions removed, no production changes, no bypass of integrity/binding validation. The precision follow-up would otherwise inherit this fixture failure. No local full fixture execution available; CI required before claiming recovery. Precision run 46296553484 was queued at check. All changes remain export-only. 60 pending donor IDs.

### M3 — bounded texture-offset subset; full dynamic lowering deferred

Resume 46bd23d2040997b46763c4554807eebf7cfbf1cd. Pinned donor zFitness/nx2androidX 7e1ea3efa76508c88753325e7e05065c81f8578b spv_texture_offsets.py blob 943ba356a842baf27b1fe822f46c8d4aeb7ea963 audited. Donor enumerates signed-four-bit offset domains, explicit LOD/gradient uses a switch, implicit sampling executes every candidate in derivative context (worst 16^2=256 samples in 2D, 16^3=4096 in 3D). Do not introduce this expansion into 8 GB Android export/runtime without performance and derivative correctness evidence. Local translator Instructions.cs already emits ConstOffset for literal offsets and Offset for register offsets. First scoped backport handles only proven constant SSA copies/constructs, literal signed 32-bit scalar/vector constants and null; no inference from loads/stores/phis, no helper functions/extra sampling/branches. Rewrite only supported sample opcodes and portable [-8,7] offsets with preserved image operand ordering. No changes for unknown dynamic offsets, out-of-range or existing ConstOffset. Thus dynamic-offset compatibility remains explicitly unresolved; no claim of full donor parity or Vulkan validity of untouched dynamic inputs. Next design: profile real affected shaders, use bounded derivative-correct lowering with real image readback for explicit and implicit paths, avoid combinatorial sampling; prioritize other core backports/profiles in parallel. Existing finalization/reflection checks, profile patches, memory-bounded bundle writer and original keys preserved. Order texture offset -> half -> precise -> profile patch; include new helper in reuse-key test and actual AST test harness globals.

Local /tmp/nx2a-offset40, dependency blobs 47b770255488615a018b20250063c396f3126ef3 and 7d78b036968dc6372343fd7a418da0c3948e656f. Isolated identity-stand-in RED python3 -m unittest discover -s tests -p test_spv_texture_offsets.py -v: 16 assertion failures, wrong image mask. GREEN actual scoped implementation: 2 tests, 16 positive cases and 3 unchanged cases, 0 failures, 0.002s. Source blob d62a5053e7838a1ac38bac0739e2d59c0e92d29f; test ff4b5ce41b71555b193c5bc24c26aa80ab57f8af. Local spirv-val unavailable, CI test validates actual output SPIR-V when installed; no image readback, no device FPS claim, no full production red-green. Previous precision run 46296553484 Vulkan job 141451739640: test_spv_precise.py 3 tests OK in 0.544s incl scalar/vector/dynamic NaN numerical readback; Android failed on prior harness checkpoint, latest fixture repair run 46296655462 in progress at check. No profile imports; 60 pending IDs. Export-only trajectory retained.

### M6a — donor profile batch 27 (export-only source imports)

Resume 11263680429ad383dec577a6802cb3ad30d47b39. Imported three standard Switch 1 title IDs from seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1, exact 10 blobs, no destination overwrite or Android registration. Source-only, recompile and device unverified. Reviewed profile identity, version, module build IDs, memory and archive dependencies; donor Apple play reports are not Android acceptance.
- 010078D000F88000: Dragon Ball Xenoverse 2 v2621440; CPK/EMZ GLSLC; MATCH_CUTS full-rate and city-rate fingerprint rules; DLC integrity; Android timing validation required. donor tree f4929507adf77418eb5713b33e86a1aa6e88aa2c.
- 010092A0172E4000: It Takes Two v196608; UE4 allocator/VA, shader archives, license-only DLC, two-controller input; Android memory and shader completeness gates. donor tree 1cd3844fe7a63482d522be4d595e37d4b037a016.
- 0100AD10102B2000: BioShock Remastered v65536; missing shadercache.nx chunked-zlib reader, Android web close reason 4 and HTML content; registration blocked until audited. donor tree 25c55db48662ad157e2b950f0bd268b3e5cfc29b.
Large TSVs retrieved by exact blob ID, recreated as UTF-8 and checked Git object hash; no Apple binaries or additional player runtime imported. Mortal Kombat 11 0100F2200C984000 v1703936 remains pending: 4,863,168-byte PSO manifest transfer repeatedly failed with HTTP/2 body error; no partial profile committed. No tests claim for source import; CI pending. 57 distinct pending IDs (34 standard, 23 nonstandard review). Both Vulkan jobs on 46297220197 passed at check; APK jobs for 46296655462 and 46297220197 in progress. Local shader_split.py has UE3/CPK support but lacks donor shadercache_nx reader; donor inflates and joins entire archive, so adapt with bounded file-backed assembly and strict framing, cross-block record checks, Android memory constraints. Next: BioShock reader and fixtures; verify CI; keep collection switching deferred.

### M2/M3 — BioShock chunked-zlib NVN shader cache reader

Resume 159f32259508da325041c6090d0de5b95775d119. Backport behavior of pinned seedds/nxnative 3ea0dd137bea5cbd24ae29dcb69c10d901ceaae1 dm/gfx/tools/shader_split.py shadercache_nx (donor file blob 994114dc960c4104766ce926331e4db447fb2215). Local shader_split.py lacks this reader. Adapt observed v13 (32 KiB zlib blocks) and v28 (explicit raw length, bounded 16 MiB) formats. Validate all block framing and bounded inflation before exposing records, reject trailing/concatenated streams, invalid lengths, oversize/recognized truncated records and empty cache. Use file-backed temporary joined bytes with mmap for cross-block NVN header/code/control scanning, preserving canonical 0x880 control bytes, label offset and existing shader key rules. Conservative limits (1M blocks, 16 MiB record code, known versions only, compressed size bounded) are policy, not universal format maxima. Scratch file checks reported free space minus 1 MiB, may still fail if quotas/concurrent writes; temporary file closes on error. Known cache basenames only, no broad heuristic for unrelated zlib assets. Production scan uses actual stage/check/skey and streams unique payloads to existing spill, compares duplicates after flush; no variant pairs fabricated. Existing tool_files glob includes new reader in split key, Vulkan translator reuse inputs unchanged. Explicit errors rather than hiding missing recognized cache. No native runtime changes.

Local /tmp/nx2a-cache41: python3 -m unittest discover -s tests -p test_shadercache_nx.py -v. Empty compiling stand-in: 4 tests, 11 failures (missing records and expected rejection), 1 StopIteration error. Actual reader: 4 tests OK in 0.005s; both format versions, cross-block records split at 97-byte boundaries, extended control descriptors, exact bytes/offsets, eight malformed variants and later-block failure before yield. Exact tested blobs 490c6f8f159c47aa7e3a881a95aa3a3605e1da16 and 4e4cb276bf58dc66b0cd81b13a7e33b63ae4288c. Full splitter integration and real decrypted game cache not tested locally; CI and real 20,419-key BioShock cache validation required, Android registration remains blocked by HTML/web-close behavior and other compatibility gates. No full production red-green claimed. 57 pending IDs. Next: Android web applet close semantics, DLC license-only metadata integrity, remaining standard-ID donor profiles; no builder playback or Phase III merge.

### M6a — donor profile batch 28 (export-only source imports)

Resume acbe20a4413686d981268ae663da5718de54e598. Runs 46296655462 and 46297220197 SUCCESS all jobs, reader run 46298200891 in progress at check. Imported three complete pinned Peanuts Native profile directories (igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc) with exact Git blob equality, only TSV/Markdown; no scripts, binaries, or existing profile replacements. Source registration and device statuses unchanged. 54 distinct pending IDs.

- 0100C2901153C000 — Yoru, Tomosu v0, tree ea7c2d45f7abc17c0ce95624942b67d07f836853. Provisional donor Linux pack only, no boot; SDK 9.5 nn::gfx GLSLC imports, 1569 MB module BSS, offline web, untested aspect patches; no Android registration.
- 0100F9F00C696000 — Crash Team Racing Nitro-Fueled 1.0.15 v983040, tree 9e22e09e8a8b490488ce821756721f1b78b8a4f6. Donor reports AYN Thor gameplay, not our fork. Missing igArchive v13 LZMA reader; two runtime GLSLC captures, multiple audio renderers, Bink2, Havok, FMOD, pacing and untested aspect patch require Android export validation.
- 01000EA014150000 — FINAL FANTASY (Pixel Remaster) 1.2.0 v262144, tree 607be4ec86fb19a16ff55fa921bfec4fcea4d602. Provisional update-derived profile, 16 GiB guest alias virtual reservation (not physical RAM), donor 5.50 GB alias high-water, chunked NVN packets v5, Unity extraction, SDK 19.2.2 and 8 GB stability require verification.

Resident Evil 4 010099A00BC1E000 remains pending despite small directory: donor includes vk_prewarm.bin, needs format/identity compatibility audit before use. No game recompilation or boot performed. Next: igArchive reader with bounded LZMA and strict archive framing, then GLSLC capture and audio prerequisites. Keep player scope excluded; no Phase III changes.

### M2 — Alchemy igArchive v13 shader extraction

Resume e0aa07075392c13857940e31e51588ff90113589. Backport format behavior from pinned igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc shader_split.py blob ba2f3b58fbfc76d39d7795660cf468aaa7d13f71 (iga_entries/iga_member/iga_shaders), not the donor's whole-member inflation. New igarchive.py reads metadata/blocks on demand, supports stored and raw LZMA blocks, validates ranges and name/block tables, bounds individual decoded blocks to 32 KiB and dictionary to 32 MiB; compressed block max 1 MiB, name scan max 8192 bytes are policy limits. Scans all members without extension heuristics, finds GLSLC magic across blocks, re-reads only candidate members into a temporary file and mmap (space preflight, no extraction of member names as paths). Production scan_file recognizes IGA magic before generic pak handling, delegates stage/identity checks to existing glslc_shaders and preserves var_pairs, merges spill-backed keys with duplicate verification. No new shader keys or fabricated captures. Per-candidate GLSLC scanner still holds one member's parsed records before spilling; double decoding of candidate members trades throughput for scratch use. Large/medium block tables implemented but not yet tested on real archives. Raw LZMA no end marker accepted when exact length and input exhausted; not an integrity/authentication proof.

Local /tmp/nx2a-iga42 python3 -m unittest discover -s tests -p test_igarchive.py -v: empty stand-in RED 2 tests/8 assertion failures (missing output and seven missing errors), GREEN 2 tests OK 0.012s, exact mixed stored/LZMA payload and cross-block magic, seven rejected malformed cases, scratch cleanup. Exact source/test blobs 750a4221f68ade9f45ff9f775a4da7571b13d82d and 26660fd42f5204d44b03f8f959cd24a2a313c916. Full scanner and Android Python CI pending; real CTR archives, donor expected 1933 distinct archive shaders plus 12 main and 2 captured shaders, need actual game validation. No full production red-green claim. 54 distinct pending profiles; no registration or native runtime changes. Next: reconcile actual GLSLC capture and multi-renderer audio dependencies, legitimate license-only DLC, remaining standard-ID profiles.

### M2/M3 — verified offline GLSLC reuse (no builder playback)

Resume 12f953cb58c1e0e8d6b936e3f6e23584b15a119a. Audit local hle_glslc.c capture hook already exists and names full outputs by FNV-1a64; shader_split.py reads version-local glslc_capture and split_shaders fingerprints those files and compares registered data rows. Android check_graphics nevertheless rejects every glslc_capture requirement. Permit reuse only for exact single registered executable version, complete module build IDs, non-derived/non-provisional profile and the exact capture name set in its shader map. New porter/glslc_inputs.py checks regular files, native header/length, FNV filename and SHA-256 receipts in 1 MiB chunks, 64 MiB per output (existing hook bound), 256 MiB total (Android admission policy); no symlink or extra capture file admission. This is content identity, not authentication. Strip inherited DM_GLSLC_CAPTURE from the split subprocess environment since the existing cache key covers version-local paths only. Reverify receipts after split, remove split key on mismatch, fail before Vulkan export. Existing upstream shader-table checks remain; no automatic capture, no capture import UI, no bundled game outputs. User-owned captures must already be staged beside the extracted version's RomFS. Profile registration remains gated; real CTR capture and full port not tested. Race checks are best-effort for trusted private build workspace, not adversarial filesystem isolation. Python FNV passes add CPU cost; no performance claim. Multiple-version and provisional/derived captures intentionally unsupported.

Local /tmp/nx2a-glslc43: python3 -m unittest discover -s tests -p test_glslc_inputs.py -v; empty compiling stand-in RED 2 failures (missing expected receipt and missing rejection), GREEN 2 tests OK in 0.003s. Exact source/test blobs 3e226754daaa93d1e30e0b0b97424921503df171 and f9efdfc9aa895136ff63dcf2c0a4030441e38341. Production pipeline integration awaits CI; no full production red-green. Alchemy 46299023533 both Vulkan jobs success, APK running at check. Audio audit: current hle_audren.c blob 8278bb122a4435a0673598608af9e3b58677bf34 explicitly logs second renderer unsupported and returns SDK success without starting its thread. Donor 0db51fe29bf32f8bc52c82435efe76b5db86b37d has 4 per-renderer slots, queues, resampler/event state and shared serialization. Do not wholesale replace current audio lifetime/route logic: audit SDK work buffer changes, render/update/close ownership, shared output slots, Android PCM route and concurrency tests before backport. 54 distinct IDs still pending. No native rendering/player changes or Phase III merge.

### M6a — overlapping donor reconciliation: Ghost Trick: Phantom Detective

Resume baf67d43d393c0a70f4168f0328b0df76eb84500. Alchemy run 46299023533 completed SUCCESS; GLSLC offline reuse 46300212337 queued at check. Compared pinned seedds/nxnative and igawa6/peanuts-native Ghost Trick (010029B018432000 v0, 1.0.0). game.tsv blob 32b96c7727a38fe26b92d26240b7eda8868d5218 identical, main/subsdk0/sdk build IDs equal. Selected Peanuts complete 8-file tree 624fe71587c047fd7a24b9b9d9ae2b7c1ac58a18, all blobs individually transferred and verified byte-identical; seedds 3-file alternative reviewed, lacks generated shader tables. No existing local profile replaced, no binaries/scripts or Apple playback code imported. Donor reports Apple gameplay, not Android proof. RE Engine SDF/GLSLC, CPU-visible ASTC flush/dirty behavior, H.264 movie, image atomics and legitimate Bonus Content DLC remain validation gates. No Android registration or actual game build. 53 unique pending IDs (30 standard, 23 nonstandard review). Continue remaining eligible profile reconciliation, offline capture supply route, multi-renderer audio ownership audit and DLC. No native runtime changes or Phase III merge.

### M2 — audio command framing prerequisite (standalone runtime)

Resume adc58a862ee1a9f4b4e34272da1f97f5f15b0386. Offline GLSLC run 46300212337 both Vulkan jobs passed, APK still running at check. Audio donor igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc hle_audren.c blob 0db51fe29bf32f8bc52c82435efe76b5db86b37d: selectively backported byte-identical cmd_size/cmd_id/cmd_on/cmd_ok section (unaligned memcpy and minimum/full command bounds for SDK 6, 8–20, 21). Local capture caller now rejects a list shorter than 0x20, checks the command before reading its size/logging, and rejects undersized DeviceSink records before reading body. No changes to SDK ABI work-size calculation, event ownership, PCM route, scheduling, or number of renderers. Existing sink payload typed loads/mix-index validity and ambiguous layout detection remain separate audit items; no general memory-safety claim. Multi-renderer donor also changes DSP work-size, scheduling and service fallback and uses shared global format selection; local PCM registry has 8 slots shared with normal AudioOut. Separate lifecycle and ownership validation is required before increasing renderer count.

Local /tmp/nx2a-audio44: copied exact existing command walker excerpt, test_audren_command_bounds.py extracts real production section. RED python3 -m unittest discover -s tests -p test_audren_command_bounds.py -v: one failure, failed !cmd_ok(q, q + 31) layout 0 (accepted 32-byte command in 31-byte remaining range). GREEN identical command: one pass, 0.091s with -Wall -Wextra -Werror and UBSan, three SDK header layouts, truncated/negative/undersized and unaligned headers. Exact tested section including sentinel 63e7e9db6db6402563df733a582dcf44b849c492, test 1a00272233a61b89dc6f5bfec0ff7ccbeb937b0f. Verified remote excerpt/test equality. Full HLE compilation/capture caller/actual audio output not locally tested. Supplementary TDD reference unavailable. 53 pending donor IDs. Next: renderer slot lifetime, per-renderer resampling/event state and safe AudioOut admission; continue eligible profiles and DLC. No builder playback/Phase III changes.

### M6a — donor profile batch 29

Resume 63428ca4ebb87b376e2084efeb77b798a59010dd. Two complete pinned Peanuts Native directories (igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc), 19 TSV/Markdown files individually transferred and verified by Git hash in batches (initial combined transfer hit connector call limit, completed all batches before commit). No existing profile replacement, no scripts or binary assets imported. 51 unique pending IDs.

- 0100F4300BF2C000 — New Pokémon Snap base v0 (display version unknown); exact tree 4c41837c45f23b5d8ed399cb7d12c009bd53bff9. Donor provisional SDK 10; 8 GiB virtual alias reservation in 8.625 GiB region to address guest region fragmentation, not physical RAM. Transition and sustained 8 GB-device memory validation required.
- 01006F600FFC8000 — LEGO Marvel Super Heroes 1.0.1 v65536; exact tree e5d9174161204c5d69759f867374c127cd4c0480. Donor provisional SDK 9.3.1, TT Nu2 DAT/NuUbershader archive, GLSLC and movie modules. Donor android_builds row is not registration in this fork. Verify DAT extraction and preserve local frame pacing before enabling.

No game export, registration or physical device validation performed. GLSLC run 46300212337 still running at check; audio framing run 46300865940 in progress. Continue remaining eligible profile imports, multi-renderer ownership and legitimate DLC. Export-only scope preserved.

### M2 — deferred audio layout selection and whole-list admission

Resume 8cec05d63dda41d59b90fc5b9c9717098efe47d8. GLSLC 46300212337 and audio framing 46300865940 both SUCCESS all three jobs. Adapt pinned Peanuts hle_audren.c 0db51fe29bf32f8bc52c82435efe76b5db86b37d startup layout detection and full-list preflight. Empty, incomplete and ambiguous startup lists must not commit SDK layout; only one successful command walk authorizes the layout. Later malformed tails rejected before histogram/PCM extraction, preserving prior layout. Existing SDK command format, sink identification, resampling, output routing and pacing otherwise unchanged. This is a capture-side check after SDK processing, not full DSP input protection. Local /tmp/nx2a-layout45, real production command walker and capture admission prefix compiled in isolation; RED python3 -m unittest discover -s tests -p test_audren_layout.py -v: 3 subtest failures at empty startup list reaching PCM stage. GREEN python3 -m unittest discover -s tests -p 'test_audren*.py' -v: 2 tests OK in 0.164s, SDK 6/16/21 fresh-process cases with malformed, ambiguous, valid and malformed-tail lists, UBSan and strict compiler flags. Exact tested excerpt including sentinel lines 020a17b2dbdb770163339b03f838cd683bc023c6 and test 297cbd2917aaced6d7f20e4ab2e6fad8583fb536 verified on remote. Full HLE/Android tests pending. Multi-renderer ownership/resampler/event state still not implemented. 51 pending donor IDs; no new registration or Phase III changes. Next: per-instance audio state and safe lifecycle, legitimate DLC and profile imports.

### M6a — donor profile batch 30

Resume c986f68c04ed495f38f86859f4d4ca8b0b11ee0e. Imported The Hundred Line -Last Defense Academy- 1.2.1 (010093C0215B4000 v589824) complete 9-file pinned Peanuts Native tree 916387c11262b415444c4748a2f8db27fe701af4. Exact hashes verified, including 1,157,310-byte shader_map.tsv via blob API. Profile is provisional, SDK 18.3.2, MVGL 64-bit archive and CRIWARE dependencies; guest FPSLocker rows are build-specific 30/60 only, not authorization to replace existing runtime pacing. No registration or device run. 50 unique pending IDs (27 standard, 23 nonstandard review). BALL x PIT overlapping donor game.tsv identical, complete Peanuts shader table preferable, but 4,434,142-byte manifest upload failed HTTP/2 body read; leave pending, no incomplete tree committed. WarioWare: Get It Together! donor build IDs match but seedds specifies depth_mode zero and Peanuts omits it; review Vulkan near-plane behavior before selecting profile. No builder player work or Phase III merge. Next: multi-renderer lifetime and resampling isolation, legitimate DLC, remaining profiles.

### M2 — explicit audio resampler ownership

Resume 4260a5f2b38baf16d71959bce73df9abf131cd14. Previous run 46302214068 both Vulkan jobs passed, Android APK still running at check. Move the 32-to-48 kHz resampler's coefficient table, history/scratch buffer and fractional phase into explicit resampler_state, as a prerequisite for donor multi-renderer isolation. Preserve existing 16-tap filter math, in-place copy and single-renderer global owner; pass its state explicitly from capture. Do not enable additional renderer threads or reset/reuse state on close until lifecycle and outstanding catch-up calls are serialized. No changed scheduling, PCM output, graphics, or builder playback. Local /tmp/nx2a-resample46: exact old production resampler excerpt ea4236fa528bf0a3eccb6aab789fa656473780d8; RED with thin adapter ignoring state on old function, python3 -m unittest discover -s tests -p test_audren_resampler.py -v, failed independent second stream expected 242 samples. GREEN same command on new exact excerpt 98f2600eaa0f4e32396e19819d9de2562cfa76c0, 1 test passed 0.132s with UBSan and strict warnings. Verifies interleaved independent streams, zero output from silent stream, odd frame phase, byte-identical split-vs-contiguous output and in-place operation after explicit reset. Test blob beb8ddd9ee6583fc267b852bd211e13d00d8fb84. This is isolated component validation, not whole HLE or concurrent thread validation; red uses adapter because new interface is absent in baseline. Supplementary TDD file unavailable. Full CI pending. 50 pending donor IDs. Next: independent renderer slots, queue/event lifetime and safe AudioOut admission, additional profile reconciliation and legitimate DLC.

### M6a — donor profile batch 31

Resume f252c39bd5ef2c323cd5de77c9439e75ce3496b2. Imported two complete pinned Peanuts Native (igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc) profile trees, 18 TSV/Markdown files with exact Git hashes including both >1 MiB shader maps. Compared seedds alternatives: exact executable build IDs match, but alternative profiles have incomplete shader tables and one-tick frame-period patches. Do not blindly mix tables or timing patches; separate timing audit remains required. Retain Peanuts handheld mode and provisional memory settings as source evidence only. Both titles need SDK 5.4.151, GFPAK/ARC/BNSH, Wwise and actual export/device validation. No registration or gameplay performed.

- 0100187003A36000 — Pokémon: Let's Go, Eevee! 1.0.2 v131072, exact tree 56da8b59ac382ed61163ce24817fdf35d3bc082a, main 5831ec64d6b696fd69e69505821b97b1.
- 010003F003A34000 — Pokémon: Let's Go, Pikachu! 1.0.2 v131072, exact tree f8ede7da85e9b68daa8cc8be98de05d20d214e86, main c208db6a4ef4361f28b8402be0f7cd9a.

48 unique pending IDs. Trails in the Sky 1st Chapter deferred for prewarm binary compatibility and timestamp policy review; remaining depth-mode conflicts still pending. Audio resampler isolated component tested; layout run 46302214068 Vulkan jobs passed, APK pending at check. No builder player or Phase III changes. Next: audio renderer lifetime and queues, legitimate DLC, further profiles.

### M2 — catch-up queue ownership and stale frame prevention

Resume 1786aad71a8ca272b4708d84792f8178135bc62c. Resampler run 46303140243 both Vulkan jobs green, APK running at check. Introduce audren_queue.h with four fixed slots and explicit owner, unsigned sequence wrap, reserve/commit/pop under existing g_order_mu, atomic count for wait/telemetry. Current single renderer owns one queue; no added renderers. Reserve zeros sample count before render_once (which can return before writing output), preventing stale PCM on slot reuse. Producer ticket now read under order lock after any wait, avoiding use of earlier tail snapshot. Consumer copies before releasing slot; queue capacity, wait limit, resampler, audio route and scheduling unchanged. This is not full concurrent update or teardown safety: last_r, render dispatch and lifetime still need per-renderer ownership, actual thread admission/drain, AudioOut capacity handling. Count outside lock is approximate. No reset on reopen until lifecycle isolation is established.

Local /tmp/nx2a-queue47, python3 -m unittest discover -s tests -p test_audren_queue.py -v: RED with new interface retaining old uncleared slot semantics, 1 failure (f && f->n == 0 on reuse), GREEN after count clear, 1 test OK 0.087s, strict warnings/UBSan. Independent queues, FIFO, full/empty, uint32 wrap and early-return silent frame covered. Header/test exact blobs 9c05881fd5d755948a4d38ce45c715ad897a5078 and 2d32164456946f56e2884c26a4f4d6a61c0c45bf. No full HLE compile or production concurrency test locally; CI pending. Supplemental TDD reference unavailable. 48 unique pending IDs. No in-app playback or Phase III modifications. Next: renderer identity and lifecycle, remaining profile reconciliation and DLC.

### M6a — donor profile batch 32

Resume 055ab905af456dea69f0879d4024020fe08cf712. Imported two complete pinned Peanuts Native directories (igawa6/peanuts-native c10d5fea0463334ce4016501c7cb69366ce526cc), 18 TSV/Markdown files individually transferred and verified by Git hash, including 1,736,378-byte and 1,885,645-byte shader maps via blob API. No scripts or binaries; no local profile replacement. 46 unique pending IDs (23 standard, 23 nonstandard review).

- 0100B63016916000 — My Time at Sandrock 1.4.2.0 v851968; exact tree 6d4cbda83439baa5d6b3341375909f3cfab4ee37. Unity 2021.3.26f1 IL2CPP, SDK 16.2.0, Wwise. Donor notes Android/Turnip character-creation allocator failure mitigated by larger guest virtual alias reservation and standard pool; later gameplay unverified. Preserve local memory budgets, validate untested aspect and display pacing settings before registration.
- 0100739018020000 — LEGO 2K Drive 1.17 v1114112; exact tree 68bf365dba7156e8a3c34c5f73148edc4b63b936. UE 4.27.2, SDK 14.3.0, Oodle shader archives, FMOD, Bink. 64 GiB donor alias is virtual address reservation, not physical memory; validate local UE allocator and real memory budgets. Donor android_builds is not registration in this fork; DLC only from user-owned verified packages.

No Android registration or gameplay performed. Source-only status retained. Queue fix committed separately; continue audio lifecycle and renderer identity, DLC and profile reconciliation. No in-app player or Phase III changes.

### M2 — AudioOut admission and setup rollback

Resume 88e516e1fd26e7b953b87541ca1476ecc854b065. Queue run 46304157854 and resampler run 46303140243 completed SUCCESS all jobs. Shared AudioOut registry has eight slots; prior au_open_at allocated the output, started notifier, bound guest event and published handle before checking capacity, then aborted the process if full. Reserve capacity under existing g_aos_lock before allocation/publication, count pending reservations against capacity, release on allocation, mutex, semaphore or notifier setup failure, atomically publish and consume reservation. Return existing RES_FAIL to guest on admission failure. Do not increase AOMAX or change scheduling, backend routing, notifier behavior on success. Internal dm_pcmout_open still aborts on a failed au_open_at and backend initialization has preexisting fatal paths; these must be addressed with renderer admission/cleanup before multiple renderers can be enabled. Do not claim entire audio lifecycle solved. Existing backend initialization order and concurrent close behavior unchanged.

Local /tmp/nx2a-admission48: real production au_open_at excerpt with platform boundary stubs, python3 -m unittest discover -s tests -p test_audio_admission.py -v RED 1 failure (exit 2: more than 8 AudioOuts open at once), GREEN 1 pass in 0.104s, strict warnings/UBSan, full registry no guest handle/event/allocation publication, allocation/semaphore/notifier failure releases reservation, 16 real pthread callers competing for final slot admit exactly one, closed slot reused. Actual output and notifier threads mocked; not real Android audio. Exact baseline and replacement excerpts including HLE_FORCE sentinel 08aaefb09a89d454090b9ba3c5a147142cfe77fe and 3d30bb49e0373ea77f26efdce622bc91cf36af03, test 2798b064a5630bf81fcc79a9ede043ea2cfd01e4. Verified remote blobs match local excerpts. Full CI pending. Direct git checkout unavailable (DNS). 46 pending IDs. No builder playback/graphics/Phase III changes. Next: internal PCM open failure handling and renderer identity/lifecycle, legitimate DLC and profile reconciliation.

### M6a — donor profile batch 33

Resume eab53d34887b6c671ec29d1fda973ad396d3a02e. Imported complete pinned FANTASIAN Neo Dimension (01001BB01E8E2000) profile, 7 TSV/Markdown files individually transferred with exact Git hashes, including 1,819,612-byte shader map via blob API; tree 25902134b859a67e0aa4d2108967230c230facd0. Base 1.0.0 and update 1.0.2 build IDs, shader tables for 1.0.2 only. Unity 2022.3.30f1 IL2CPP/NVN; donor reports 1 GiB pool exhausted during fresh-save startup on Android and profile now uses 2 GiB pool. No global pool policy changed; memory, shader coverage, build registration, actual game export and device stability require verification. 45 unique pending IDs (22 standard, 23 nonstandard review). No existing profile replaced, no scripts/binaries imported. No builder player or Phase III changes. Continue internal PCM admission and renderer lifetime; legitimate DLC and profile reconciliation remain outstanding.

## Integration candidate — Phase III handoff (2026-11-29)

**User direction:** finish the synchronization so Phase III can resume; defer compatibility expansion rather than indefinitely blocking the performance branch. This candidate does not declare unfinished milestones complete, promote source-only profiles, release a build, or move the performance branch. The original checklist remains open where evidence is missing.

### Ancestry and preservation

- Sync parent 3c9de0610872f1a053f36c172af065e635c2e86a; performance parent ff5f69eac930aaabea59cf489b37450c80658da3; common ancestor a3b8802984151d49f2a2115b8caf6733d2cdf1c2. The performance branch has exactly one exclusive commit, changing only tests/test_ue_memory_pressure.py. Its blob 9aabfe23f66f612faf7b40de170e1b7e7ade9dd4 is already identical on sync. Reconcile history by a two-parent commit on the sync branch, using the sync tree plus workflow and roadmap changes only. No reset, force-push, squash or loss of intervening commits.
- Compared complete directory listings against performance parent: Android builder src/main identical; native Android changed build.py, collection_launch.c/h, front_player.c, gfx_vk.h/core.c/shader.c, java and tools. In native Vulkan core, additions are the sampleRateShading capability field/assignment and guard against SampleId modules when unsupported. Shared hle_nvn.c changes the shader-key hash only for profile-declared metadata skip ranges. Other files in native Android root (including reconstruction, LSFG, pacing and device fixups) and NVN directory unchanged by exact object identity. Exported Java additions CollectionBinderOwner/CollectionSwitch and front_player collection freeze are dormant staging, not a validated collection execution route. No new player work authorized.
- Audio audit: internal dm_pcmout_open fatal failure path is byte-identical to the performance baseline. New guest AudioOut admission releases reservations and returns failure instead of exceeding registry capacity. Preserve current single-renderer mode, avoid unvalidated early PCM initialization/teardown changes during closeout. Internal failure recovery, multiple renderer identity, callback drain, event/queue ownership and real Android audio tests remain backlog; any regression on existing titles blocks integration.
- Fix CI path filter oversight: native host-only and game-profile-only pushes/PRs now trigger Android validation when on already eligible branches. No secrets, signing, tests or job requirements changed.

### Required acceptance gates (do not mark complete without evidence)

- [x] Verify both remote parents and exact exclusive performance test blob.
- [x] Audit Vulkan/NVN file identity and scoped runtime differences; preserve Phase III state.
- [ ] Candidate full workflow on the actual two-parent commit: both Vulkan jobs, Python 3.14 test suite, native link checks and signed APK. Record actual run, test/skip counts, artifact and revision; fix failures without weakening assertions.
- [ ] FFR 1.0.1 fresh recompilation and exported APK on S25 FE Xclipse 940 RADV and representative Samsung driver path: compare known baseline at matched settings; rendering, source FPS excluding LSFG, reconstruction/sharpening, LSFG, frame pacing, stalls/crashes and memory high-water. Include sustained gameplay, menu open/close and docked/handheld cases. Record exact build/package/driver and diagnostics.
- [ ] Representative Adreno 650 regression: actual exported APK, graphics correctness, sustained pacing and stability. Device evidence cannot be produced from CI alone.
- [ ] Review candidate; only after applicable gates pass and performance ref still equals expected parent, advance performance branch by fast-forward (or reconcile any newer commits, repeat gates). Retain sync branch. Run gates again on performance integration head.

### Explicit follow-up compatibility backlog (not completed or waived)

45 unique donor IDs remain (22 standard-ID candidates, 23 nonstandard-ID candidates). Inventory unchanged; no new registrations. Defer remaining donor imports/reconciliation and binary/depth/timing conflict reviews; exclude non-Switch1 IDs from current Android target until independently reviewed. Source import, registration, recompilation and device validation remain separate. Keep Dragon Ball Sparking! ZERO, multi-program standalone collection launch, actual merged/compressed package cases, verified license-only DLC and further Maxwell/texture-offset parity open with the original evidence requirements. Preserve strict content integrity, no fabricated capture/license data. Full multi-renderer support and automatic GLSLC acquisition remain follow-up work. Existing shared paths still require regression gates; deferred features must not be advertised as complete. The user can resume Phase III on the existing performance branch in parallel without prematurely merging this candidate.

Prior run 46305984441 (audio admission parent eab53d3) at this check: resolution-validation / host-and-spirv completed/success; resolution-validation / real-vulkan-raster completed/success; apk completed/success. No full local checkout (git ls-remote DNS failure); no local full-suite or physical-device results. The candidate's CI is required regardless of earlier green runs.
