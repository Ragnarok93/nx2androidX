# Update tab: FPS and content updates

Starting checkpoint: 9d8963f011971c15bf54976acb448349850ab8fe, existing rollback branch.
- Runtime FPS: opt-in flag travels from Update screen through request and CLI.
- Existing profile and rewrite compatibility gates remain mandatory. Check all registered module IDs before enabling a built-in FPS path.
- Signed nx2a-fps60 asset is a fixed-mode setting consumed after env.txt, not a guest executable or game archive change. Existing runtime-only updates preserve this asset.
- External FPSLocker configs with unknown code cuts are deliberately not applied in place without the original NSO.
- DLC: use a verified content update with exact installed version and add-on inventory; never silently remove existing content. Shader-bearing content must use the normal shader pipeline.
- Validation: focused Python tests, full Android CI, embedded/companion installation and gameplay on device. CI/device verification pending at this checkpoint.

## Content checkpoint
- Add repeatable --dlc paths, standalone verified AddOnContent CNMT metadata (parent title and minimum application version), same-version rebuild when no update is selected, and original add-on retention via a separate staged merge tree.
- The normal shader/rewrite pipeline handles shader-bearing DLC. Source dumps for the installed version are still required, and shader/guest cache reuse is conditional. An asset-only no-recompile DLC path and missing-shader-only translation are not claimed.
- Existing add-on IDs cannot be replaced via Add DLC; this prevents an unverified downgrade. Retain the old companion folder if required.
- No device verification or full CI result yet.

## Retention hardening
- Staged add-on trees use hard links or physical copies, never relative symlinks across directory moves.
- Preserve empty DLC directories in exported packs and ZIPs. Permit explicitly selecting the current update version when adding DLC.
- Allow additional shader keys/facts/pairs in a private build profile while requiring existing reference entries to remain intact. Strict normal shader reconciliation remains unchanged.

## CI repair checkpoint
- #701 succeeded. #702 passed Python and native checks, then failed Kotlin compilation because the DLC picker resolved a Compose resource in onClick. #703 passed Vulkan checks but four shader selection fixtures lacked Options. Hoist the resource into composition, supply explicit options in fixtures, and preserve strict non-DLC reconciliation calls. Add a private DLC shader-extension test. Targeted local method harness: four checks passed; full CI and device validation pending.
