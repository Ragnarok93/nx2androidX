# Update tab: FPS and content updates

Starting checkpoint: 9d8963f011971c15bf54976acb448349850ab8fe, existing rollback branch.
- Runtime FPS: opt-in flag travels from Update screen through request and CLI.
- Existing profile and rewrite compatibility gates remain mandatory. Check all registered module IDs before enabling a built-in FPS path.
- Signed nx2a-fps60 asset is a fixed-mode setting consumed after env.txt, not a guest executable or game archive change. Existing runtime-only updates preserve this asset.
- External FPSLocker configs with unknown code cuts are deliberately not applied in place without the original NSO.
- DLC: use a verified content update with exact installed version and add-on inventory; never silently remove existing content. Shader-bearing content must use the normal shader pipeline.
- Validation: focused Python tests, full Android CI, embedded/companion installation and gameplay on device. CI/device verification pending at this checkpoint.
