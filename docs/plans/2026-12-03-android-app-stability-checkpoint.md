# Android application stability checkpoint

## Source and verification

| Item | Revision or run |
| --- | --- |
| Development baseline | [`c1e307430b7a`](https://github.com/Ragnarok93/nx2androidX/commit/c1e307430b7a204cade4dd2cb315f0f56207fad8) on `test/ffr-fp-lowering-rollback-20261129` |
| Baseline Android build | [47197646692](https://github.com/Ragnarok93/nx2androidX/actions/runs/47197646692), successful |
| Driver persistence and companion setup | [`d9dbd2926679`](https://github.com/Ragnarok93/nx2androidX/commit/d9dbd2926679b297573914f70b378a09ee6e5555) |
| Build resources and runtime dialogs | [`293df056af7a`](https://github.com/Ragnarok93/nx2androidX/commit/293df056af7acae9e28129beffb9d6f8c9265630) |
| Launcher lifecycle and native colors | [`4b49b6f92fc8`](https://github.com/Ragnarok93/nx2androidX/commit/4b49b6f92fc83a96941af897dc45600b60025342) |
| Source under test | [`4feadbd613dc`](https://github.com/Ragnarok93/nx2androidX/commit/4feadbd613dc4e80b48ba8303e0416d9ade7ea42) on `fix/android-app-stability-20261203` |
| Candidate Android build | [47203899427](https://github.com/Ragnarok93/nx2androidX/actions/runs/47203899427), successful |
| Signed builder APK | [nx2android-android-apk](https://github.com/Ragnarok93/nx2androidX/actions/runs/47203899427/artifacts/15773599558) |
| BC4 Android diagnostic | [nx2a-android-bc4-driver-probe](https://github.com/Ragnarok93/nx2androidX/actions/runs/47203899427/artifacts/15772203869) |

## Resolved defects and verification

| Subsystem | Change | Evidence |
| --- | --- | --- |
| Driver setup | A versioned atomic per-game preference records the system driver, an installed custom driver, or the APK's packaged default. Missing files and startup failures have a recovery route. Reset reopens setup even on a previously played installation. | JVM persistence harness and native parser tests exercise interrupted writes, fresh and cancelled setup, explicit defaults, relaunch, migration, replacement of the data pack, missing drivers, concurrent reads and reset. |
| Vulkan startup | For manifests with the bootstrap launcher, failed Vulkan loader or device initialization leaves a choice-specific recovery receipt. On Android 11 and later, exit history can also identify a crash while Vulkan startup was in progress. | Native receipt and parser fixtures. Live driver injection failure, Android exit reporting and recovery remain device tests. |
| Companion setup | The app remembers a verified document-tree choice when the provider grants persistent access. It verifies the cached or public manifest off the UI thread and serializes activation of the private data pack. | Split-launch, storage, and APK packaging tests. Provider permissions, process termination and rotation require Android validation. |
| Embedded setup | One archive pass verifies and extracts into staging. New exports include an uncompressed size hint for storage preflight. An activation receipt without a manifest triggers re-extraction. | The JVM archive fixture checks the full SHA-256, including the ZIP trailer, exact extracted bytes and insufficient space. |
| Builder resource budget | Each stage can recover its worker budget against the user's original limit when more RAM becomes available. Build log delivery has bounded backlog, and foreground notifications change with the displayed stage. | Worker-pressure recovery fixture and host suite. Physical thresholds retain the existing limits pending workload measurements. |
| Builder storage and diagnostics | Diagnostic tails stream through a shared buffer. Existing compatible workspace products remain available after a failed build. | Existing workspace and storage tests plus shell checks. Android JVM coverage runs with the candidate workflow. |
| Lossless shader import | A single active import verifies the replacement before atomically publishing it. A failed replacement preserves the previous DLL. | Standalone Java compilation and Android packaging. Device picker and Vulkan integration are outstanding. |

## Exported-game UI inventory

| Surface | Implementation and verification status |
| --- | --- |
| Startup loading, first-launch driver setup, and startup failure | Bootstrap uses shared Java-view colors, typography, rounded actions, and an indeterminate indicator. Background completion waits for a resumed launcher before native handoff. |
| Companion folder and validation, import progress, and retry | Shared Java runtime dialogs lead into Android's Storage Access Framework. A legacy direct-folder build developed with Java uses the shared text-entry dialog. |
| Driver selection, import, selection failure, retry, and manual reset | Shared selector used at first launch, from Graphics and in recovery. Available name, driver version and Vulkan metadata come from the installed archives. |
| Embedded pack extraction and failures | Shared progress and error UI around the existing private staging protocol. |
| Keyboard and external display audio | Java dialogs use the runtime colors and shared actions. The Android IME and document pickers remain system UI. |
| Save import and export, diagnostic export, and Lossless shader feedback | Shared transient status treatment surrounds native callbacks and system document pickers. |
| Pause menu, graphics, LSFG, reconstruction, RCAS, diagnostics, save management, and exit controls | Continue in the native settings and overlay renderer. Dark palette roles now match the Java dialogs. Existing control IDs and native implementations remain in place. |
| Gamepad and FPS overlays | Continue through the native overlay path with existing assets and scheduling. Full Expressive redesign and accessibility review remain open. |
| Optional historic launcher and Java-free NativeActivity exports | Historic launcher and platform fallback preserve their existing routes. Full UI unification requires a replacement launcher or export. |
| Runtime update notifications | The builder owns the Update and installation workflow. Android owns install confirmations. There is no new in-game update notifier. |

The builder uses public Material 3 theme APIs with the existing blue color roles and Expressive typography and shapes. The pinned Material3 1.4.0 hides the Expressive theme entry point in Kotlin, as confirmed by the earlier signed build. The revised theme keeps the pinned dependency. Exported games use a small Java view layer and the existing native renderer. The Java UI avoids packaging builder Compose dependencies. Full visual acceptance includes TalkBack, large text, display scaling, portrait and landscape insets, contrast, light and dark appearances, and controller focus across all native menus.

The host suite completed 1,430 tests with 16 skips after replacing fixed white-label assertions with a foreground and background contrast test. Local LeakSanitizer leak detection was disabled because the executor runs under tracing. The candidate GitHub workflow completed 1,453 Python tests with 13 skips, the builder’s debug JVM tests, the Vulkan software raster and SPIR-V validation jobs, and the Android native link and JNI symbol checks. The standalone native smoke build reported ELF build ID `c374ffb63e11879a`. The signed APK passed certificate and source stamp verification. Its SHA-256 is `3aebe2bdaea132bf706620aa5247a0ab4be07d6492e8915f25294b71d785cf42`.

## Measurements

| Metric | Baseline | Candidate | Scope |
| --- | ---: | ---: | --- |
| Signed builder APK | 369,493,552 B | 369,507,524 B | GitHub Actions signed outputs. Increase of 13,972 B. |
| Standalone runtime DEX | 122,672 B | 142,188 B | Same Java compiler, Android API 35, D8 9.5.34, min API 29. Increase of 19,516 B. |
| Embedded first-run archive bytes read | Two full archive passes | One full archive pass | Archive fixture confirms the final digest includes trailing ZIP data. |
| Synthetic embedded extraction | — | 128 MiB extracted with a 16 MiB JVM heap limit | Content hash and extracted byte count verified on the host. This is a streaming regression check. |
| Build-stage log-copy buffer | Up to 1 MiB per log | One reusable 64 KiB buffer | Buffer size from implementation. Process memory was not measured. |
| Companion file-copy buffer | 1 MiB allocated per file | One 1 MiB buffer per import | Buffer allocations from implementation. Device performance remains unmeasured. |

## Update compatibility and next work

- A supported same-signer runtime update replaces the native host and DEX while preserving the package manifest and content. Existing exports with the bootstrap entry point receive the setup changes without guest recompilation. Older manifests that launch directly retain manual driver changes and the existing legacy driver fallback. A new export is required to introduce the bootstrap entry point to those manifests through current tooling.
- No connected Android device, emulator, or game dump was available during host verification. Validate install and update behavior on the Galaxy S25 FE with JimVulkan RADV and Samsung Vulkan, and on the Galaxy S20+ with Turnip and system Vulkan.
- Record device PSS and RSS, managed and native allocations, Vulkan memory, build time, temporary disk use, launch latency, APK size, gameplay pacing and session stability. Include 4 GB, 6 GB and 8 GB physical-RAM cases, storage pressure, background reclamation, rotation, force stop, and device restart.
- Exercise Final Fantasy Resonance, Breath of the Wild, Tears of the Kingdom and Dragon Ball: Sparking! ZERO using exact APK, runtime and driver identities. Host tests cannot establish measured title or GPU acceptance.
- Continue auditing build-history I/O, process restoration for import and update, and native overlay accessibility. Preserve the existing Vulkan, reconstruction, frame generation, pacing, recompiler, game save and DLC behavior as those changes are validated.

## Device startup ANR follow-up

Breath of the Wild on the Galaxy S25 FE reached `GameActivity` after the runtime update, then stopped processing the launcher window's focus-loss event. The app's ANR main-thread stack showed `NativeActivity.onInputQueueCreatedNative` waiting in `usleep` in `libdmhost.so` (build ID `40fdb2cc13de7def`). The standalone input callback waited for a looper that starts only after Java has completed game-data validation on the main thread.

The input callback now records the queue and returns. The input thread attaches the live queue once it publishes its looper. Queue detach and replacement are synchronized with event snapshots, and game input handling runs outside the queue lock. The focused native and Java host suite passed 34 tests, including both initialization orders and queue destruction/recreation during dispatch. Physical launch acceptance on the updated runtime remains open. The capture established the deadlock for Breath of the Wild. Final Fantasy Resonance still requires a successful reproduction with the updated runtime.

The [follow-up Android workflow](https://github.com/Ragnarok93/nx2androidX/actions/runs/47209346186) passed on `ab4562a9942d2fc1e7369a3ca1c377b8be2d7a3b`. It ran 1,454 host tests with 13 skips and passed the builder JVM tests, Android native link, Vulkan raster and SPIR-V validation. The [signed builder APK](https://github.com/Ragnarok93/nx2androidX/actions/runs/47209346186/artifacts/15775844766) passed signing and source stamp verification. Its APK SHA-256 is `8c5823d9059ebd6a0e62036f2274c51f63d4b56c6e220b3d2954276c9d26dc8e`. Use Runtime Update for the existing BOTW export to deploy the native fix without recompiling the game.
