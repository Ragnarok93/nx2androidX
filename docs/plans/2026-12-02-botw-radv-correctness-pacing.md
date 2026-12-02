# BOTW Xclipse 940: pacing and first-bad-pass investigation

Baseline: BOTW 1.6.0, runtime 1c578afaba7e7de29cf340d9140028bc5849030f,
JimVulkan/radv-xclipse v1.9.0 (cc87fdf71267dd0acc3b470920a6566a1a46f0be),
capture nx2android-render-diagnostics-20261202-031635.zip. The capture is
Performance level, so it cannot establish the first incorrect HUD draw.

## Pacing

The baseline reported a generated acquire taking 62.77 ms with a nominal
16.67 ms timeout. Required acquires also exceeded 25 ms. The RADV
ready-but-late recovery policy previously excluded generated output and
non-60 native cadence. The opt-in profile now covers both output kinds;
zero-timeout optional acquire and measured cooldown preserve real-frame
priority. Device acceptance is still required: compare native and fixed
2x separately, count accepted generated images and optional cooldowns,
and correlate real FPS, P95/P99 source intervals, WSI acquisition and
accepted-to-display delay. Do not use output FPS as source FPS.

## Rendering

Reference the exact JimVulkan revision above:
- radv_formats.c:383-423 maps BC formats to internal carriers.
- radv_image_view.c:524-544,598-622 implements logical BC4-to-BC3 swizzle.
  Do not apply that carrier mapping a second time in NVN.
- radv_formats.c:1355-1359 rejects block-texel-compatible creation for
  emulated formats in the format-properties query.
- radv_meta_copy.c:400-495 and 1022-1065 regenerates the hidden sampling
  plane on copies, including block-to-texel extent conversion.
- radv_image.c:1228-1245 can alias compressed and carrier planes for
  selected BC families; raw readback is not necessarily original blocks.

Capture Snapshots with FG off, RCAS off, no upscaler, native scaling and
the stamina wheel visibly corrupted. Inspect pass_dump_manifest.tsv,
surface_usage.tsv, surface_samples.tsv/raw and gpu_draw_inputs.tsv.
The surface catalog now records actual logical Vulkan view swizzles,
explicit unresolved bindings, compressed stand-in parent identity and
draw-state blend factors/constants for single-color no-depth passes.
Compare first incorrect pass and same input under Samsung ICD if
available. Do not infer a BC4 fault merely from the screenshot.

For GPU-authored BC resources, compare exact mip/layer copy coordinates
and original-vs-carrier bytes. Test DM_VK_BC_DRAW=2 only as a controlled
experiment; it still rejects incomplete block mip chains. Do not
globally force CPU BC decode or disable all compression. Test alias
knobs individually, including BC5/BC7 alias behavior; preserve current
DCC compatibility until a resource-level comparison supports a change.

## BC4 block-view capability correction

On RADV with BC4_UNORM carried by BC3, query the exact image creation
combination. Only when the block-compatible request is explicitly
unsupported, use a separately verified sampled backing without the
block attachment/extended usage flags. Allow the existing stand-in
for eligible 2D BC4 resources in mode 1; preserve mode 0, other BC
families, and all other drivers. BC4 via EAC can alias its original
plane, so do not extend the raw-block copy path to that carrier.
A rejected/disabled stand-in must not be passed as a compressed
color attachment. Full-chain 2D resources that do not fit a stand-in
remain unsupported and are reported instead of pretending the
attachment is valid. This is an API-contract correction, not proof
of the stamina wheel's root cause.

## Remaining device experiments

- A/B 128/256/512 draws per command buffer and ordinary pass-boundary
  submission on RADV only; measure replay CPU, GPU busy, submit stalls
  and visual correctness before selecting defaults.
- Compare DCC compatibility independently of BC carrier changes.
- Capture triggered driver profiler (debug.mesa_xclipse_prof=t,20,g)
  and correlate XPROF with source-correlated runtime telemetry.
- Compare quiet performance without diagnostics, then repeat capture.
- Retain existing Adreno configuration and regression test both GPUs.
