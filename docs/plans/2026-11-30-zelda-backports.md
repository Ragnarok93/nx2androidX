# Zelda profile backports — 2026-11-30

Target branch: test/ffr-fp-lowering-rollback-20261129. Starting head: 42d2b30b01c33c4122857b6bfcc32535e0d672bf; successful Android app #705, run 46555414434. Keep this branch and its FFR/Sparking Zero changes; no donor wholesale merges.

- [x] Z0 Verify branch and donor profile hashes; current BOTW and TOTK executable patches already include native internal render-scale stubs. Do not replace these with Apple screen-shape code.
- [x] Z1 Adapt BOTW command-buffer batching from zFitness/nx2androidX e05da34df71d5e9d6ab8b5d518f8cba6738ef0c6 (#515): 32 -> 128 draws. Source-level check: one active row changed; all other environment settings retained. Upstream S25 Ultra/Turnip evidence only; no local device acceptance yet.
- [ ] Z2 Reconcile Peanuts Native eb40bc6bc7dee0d39e093cb05f63b41ee5393c5a cave uniform visibility with existing CPU-ready and deferred update paths. Existing tests/test_cpu_handle_readiness.py and tests/vk_cpu_handle_readiness.md cover GPU-produced descriptor readiness; absence of donor env name is not evidence of missing behavior. Reproduce exact pass-break/update/storage-pointer order before changing shared runtime.
- [ ] Z3 Demand-based performance policy from cb9d38f16529bc2a385c1215dc5787a8944228db. Keep existing KGSL guard and source-based ADPF/Phase III behavior. No need-mode profile rows until matching runtime support and regression tests; avoid Adreno-only control on Xclipse.
- [ ] Z4 Reconcile fractional FPS plans from Peanuts Native for BOTW 1.9.0/1.6.0 and TOTK 1.4.3; validate exact expected bytes, timing, movies and physics, and preserve independent presentation/LSFG. Keep current FPS patches until equivalence proven.
- [ ] Z5 BOTW 1.6.0 shader-map union, version-specific build registration and compatible extraction; no registration until complete verified tables and matching timing support.
- [ ] Z6 Function-matched frame-step and movie timing, targeted shader extraction, visibility-counter translation and pipeline prewarm candidates; independently test and preserve current Vulkan path. Match scene-scale ownership to existing reconstruction rather than adding a second owner.
- [ ] Z7 CI on each landed change (Python suite, Vulkan validation, signed builder); device acceptance on S25 FE Xclipse RADV/system and S20+ Adreno Turnip/system. Compare source FPS, frame pacing, image correctness, memory and sustained stability with current baseline; FFR and Sparking Zero regression gates.
- [ ] Z8 Widescreen remains experimental. Direct upstream b7bb9627b1cc2c3fd342d18cdac97a18cf61f226 reports no effect on presented crop; no default enablement.

Local full checkout unavailable (github.com DNS failure). This checkpoint changes only the BOTW profile and this roadmap. No gameplay or full local test claim. CI is triggered by the profile path.
