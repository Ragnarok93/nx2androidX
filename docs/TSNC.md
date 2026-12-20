# Experimental texture compression on Android

Native BC rendering remains the default. No game assets are rewritten. This
branch can trim idle native arrays under pressure and run a decoder test in the
standalone Vulkan runtime. No driver fork, root or neural accelerator is needed.

## Reading cache measurements

Every 300 real presents, the existing texture sweep emits `[bc-residency]`
when native BC is enabled. `required` and the seven family totals count
VkMemoryRequirements.size for each cached native BC image once. They exclude
CPU-expanded images, allocator padding between images, private views and
retired objects. These bytes overlap allocator slabs. They do not measure
physical RAM or imply an equal amount can be reclaimed.

- `cold` counts images unused for 1,800 presents or more.
- `arrays` counts images with more than one layer.
- `cpu_candidates` counts mipmapped images with a recorded complete CPU
  upload and no known conflicting writer or alias. `cold_candidates` is the
  intersection with cold images. The categories overlap.
- `cold_arrays`, `candidate_arrays` and `cold_candidate_arrays` show how much
  of those totals belongs to arrays. A single access makes the whole image
  active. A bound array view cannot prove which layers a shader used.

A candidate can still be a UI texture, an array, or unrelated to any material.
These counts cannot authorize eviction or replacement. A future substitution
needs a current content check, compatible sampler and view semantics, a verified
material grouping and a way to restore native content on any conflicting use.

## Reclaiming idle native BC arrays

The feature branch enables pressure-based trimming by default. Set
`DM_VK_BC_ARRAY_TRIM=0` before launching the runtime for a baseline.
Disabling pool pressure trimming also disables array trimming. User pass
capture and texture dumping suppress eviction, so compare ordinary runs
using the runtime log. The neural decoder remains opt-in and separate.

At most one array per 300 real presents can be retired when the latest
MemAvailable sample is below 1 GiB and no older than five seconds. The
runtime rechecks pressure after the normal dirty-page sweep. It chooses
the oldest eligible image, breaking ties by allocation size. Both lookup
and CPU upload tracking must have been idle for 1,800 presents. The
last GPU fence must have retired. Only dedicated, mipmapped native BC
2D arrays up to 64 MiB with a complete guest upload qualify. Shared slabs,
sparse or storage images, aliases, presentation backings and images with
known GPU writes stay in the cache. No individual layers are discarded.

A bounded table remembers up to 64 storage identities without retaining
guest data. Pool teardown and conflicting allocations invalidate records.
An exact match needs a full upload of the current guest bytes, including
when the registration serial changed. Incomplete staging keeps the image
unavailable and retries after four presents. A return within 5,400 presents
pauses further trimming for 5,400 presents to limit repeated reloads.

The regular log totals describe the cache before trimming. The separate
`[bc-residency] queued cold array` line reports Vulkan allocation bytes
queued for deferred release. Check `[bc-residency] restored` for the CPU
time of the successful upload attempt in nanoseconds. Compare frame times
during scene changes and process memory on device before claiming savings.

## Uploading native BC arrays

When consecutive layers of one mip use adjacent, tightly packed regions in
the same staging buffer, the uploader emits one multi-layer copy region.
It keeps individual scratch allocations and dirty checks. A buffer change,
padding, a new mip or a skipped layer breaks the run. Native eight-byte BC
blocks use eight-byte staging alignment so the smallest mips can also merge.
Sparse, aliased and software-decoded paths keep their existing copy rules.
This reduces command recording work during uploads. It does not reduce the
number of bytes needed to store a bound texture.

## Returning idle upload memory

With native BC, a burst of array uploads can leave many 8 MiB staging
buffers in a submission slot. After the GPU fence and slot retirement both
complete, the runtime keeps the first 16 MiB or more of staging capacity.
It releases at most one excess buffer per slot recycle after five seconds
of observed inactivity. Reuse restarts the interval. The existing pressure
and CPU decode rules still apply. Set `DM_VK_BC_SCRATCH_AGE=0` at launch
to disable this aging policy. Disabling pool pressure trimming also
disables this policy. This releases staging memory only.

## Screening an exported diagnostics ZIP

Run `python3 devtools/tsnc_candidates.py capture.zip`. This reads the
surface usage tables directly from the ZIP. A full GPU capture now emits a
`tsnc-screen` marker and up to 64 distinct three-binding checks per capture.
Metadata-only mode does not inspect guest contents. No source texels are
exported by these checks. The renderer screens at most 32 candidate inputs
per draw and admits at most 8 MiB of source ranges per capture. It records
effective sampler states for the first 256 registered samplers without
extension chains. An unknown sampler fails the check.

The three `tsnc-binding` rows for a group carry a common status. A pass
requires current complete CPU uploads, disjoint guest ranges, matching
supported samplers, and three direct SPIR-V samples in the same fragment
entry block or basic block of that function. The coordinates and any explicit
LOD or gradients must use identical SSA values. Each descriptor must be
loaded and sampled once. For BC1 RGBA with exposed alpha, every mip is
deswizzled and checked for transparency. The checker compares guest bytes
to the recorded upload hash and tests dirty pages before and after inspection.
The report distinguishes `shared-implicit`, `shared-lod` and `shared-grad`.
It lists rejected checks by reason. Budget limits and unsupported shader
patterns can exclude viable groups. Once any screening rows exist, the
report excludes all unverified observations, even in a mixed archive.

For older archives the tool labels estimates `unverified`. It groups three distinct
single-layer, mipmapped BC images first observed together on a fragment draw
with matching dimensions, mip count and shader. It requires matching slot
and element assignments in two or more distinct captured submissions. Four
observed bindings of three images can have different UVs and are excluded.
The scan accepts only BC1, unsigned BC4 and unsigned BC5 with known component
mappings and matching storage and view formats. It rejects known writes,
changing layouts, overlapping guest ranges and groups that would grow.
The output lists each slot's channel mapping and marks BC1 RGBA views that
use alpha with `needs_opaque_proof`. The estimate includes those conditional
candidates. The capture metadata alone cannot establish opacity. It picks the
largest estimated savings first and avoids counting the same allocation twice.
The five largest repeated array bindings are ranked separately by guest range
size. They are excluded from the TSNC estimate.

The estimate compares tightly packed BC mip bytes against four BC1 surfaces
at downscale factors 1, 1, 2 and 2 plus the 7,472-byte FP32 model. It excludes
allocator padding, any retained original textures, transfer buffers and
decoding costs. Repeated descriptor bindings may be suppressed in the capture.
Legacy rows cannot establish UV equivalence or opacity. Neither screen
establishes texture semantics, quality or actual RAM savings. Verify these independently before replacing a binding.

## Running the decoder check

Set `DM_VK_TSNC_PROBE=1` in the exported game's runtime environment before
Vulkan initialization. The default is off. Look for `[tsnc]` in the runtime
log. The probe runs once before threaded command recording and respects native
BC1 disablement. It has no effect on game texture selection. It uses private
Vulkan objects and a two-second fence timeout. On timeout they remain allocated
until device teardown because a pending submission may still use them.

Without a file the probe checks 144 synthetic values and padding against the
CPU reference with absolute tolerance 0.00001. To test a real bundle also set
`DM_VK_TSNC_FILE` to the path of an immutable, readable file up to 128 MiB.
The reader accepts canonical TSNC v1 and v2 with four BC1 pyramids and FP16
or FP32 weights. It supports 12 inputs, two 32-unit ReLU layers and nine linear
outputs. Nonfinite coefficients, unsupported networks, invalid offsets, extra
bytes and incomplete mip data fail before command recording. The optional
SDK hash is metadata only. The caller must keep the file intact during mapping.

The file probe uploads all latent mips. It compares up to three 8×8 tiles per
output mip, covering the origin, centre and far edge. Output level k selects
latent level (k / output mip count) × (latent mip count − 1), as in Intel's
SDK decoder. Point sampling and eight-bit rounding precede FP32 inference.
Readback is bounded to two 2,880 × 12 float arrays for samples and results.
The staging buffer and GPU images each add roughly one copy of the compressed
payload during validation. This probe measures numerical agreement only.

- `max_input_u8` compares GPU and CPU BC1 samples in 8-bit units, allowing
  two codes for interpolation and rounding.
- `max_network` measures absolute inference error on identical GPU samples.
  The tolerance is 0.0001.
- `max_end_to_end` reports absolute error with independent CPU and GPU
  sampling. It includes any amplification of BC1 differences by the network.

## Sampling a compressed material in a fragment shader

File mode also draws a full-screen triangle into three 16×16 floating-point
attachments. The first 64 fragments use explicit levels of detail. The next
64 use explicit UV gradients and another 64 use fine screen derivatives
over sixteen 2×2 pixel groups. The CPU uses the known gradients of each
group as an independent reference. The final 64 exercise component mappings
including RG11, RGGG and RRRR from the captured bindings. The fragment shader reads the four BC1 pyramids
and the packed model directly. It never allocates the decoded mip chains.
All three RGB outputs share a single network evaluation per footprint texel.

The sampler computes the isotropic footprint in output texels before wrapping.
It applies LOD bias and bounds, then selects separate magnification and
minification filters before choosing mips. It merges repeated edge texels
within a filter footprint and skips the second latent fetch at integer LOD.
The Vulkan state converter requires three matching 2D samplers. It rejects
anisotropy, comparisons, unnormalized coordinates, border modes, extension
chains and differing LOD or filter settings. The converter is exercised in
the probe only. Native implementations may approximate the mip calculation
differently, particularly near a nearest-mip boundary.

The sampler supports point and bilinear filtering, nearest and linear mip
selection, and independent clamp-to-edge, repeat and mirrored repeat for U
and V. It decodes each texel, rounds to RGB8, converts any flagged sRGB
triplet to linear light, blends and applies the view's component mapping. Trilinear filtering can cost eight
network evaluations per fragment. The probe covers the full base view,
finite UVs within ±16,384 and no anisotropy. Missing color channels use
zero and missing alpha uses one. A BC1 RGBA view that reads alpha in any
output needs a current, tightly packed native snapshot of every mip. The
converter rejects a missing or malformed snapshot and any transparent
texel inside the image. It ignores padding outside odd-sized mip edges.
This check belongs on material admission, never on every draw.

Look for `[tsnc] fragment pass` and `max_abs`. All 256 queries and twelve
output channels are compared with independent CPU sampling. The maximum absolute
error threshold for a supplied file is 0.02 in normalized sample units.
CI also runs an odd-sized, endpoint-only BC1 fixture with an error limit
of 0.00002. These limits check implementation agreement. Image quality
against the original uncompressed material requires a separate comparison.

## Verification

Run `python3 -m unittest discover -s tests -p 'test_vk_tsnc*.py'` and
`python3 -m unittest discover -s tests -p 'test_vk_bc_*.py'`. The cold-array
fixture uses the runtime sweep and reload code with simulated fences and staging.
Run `python3 tests/run_vk_tsnc.py --bc-cold` with Vulkan headers and a BC-capable
driver to recreate 83-layer BC1 and BC7 arrays. This test runs the Android
upload loop with synthetic, already deswizzled blocks. It forces a staging
failure, changes all source bytes, retries and checks all ten mip levels
by GPU readback. It checks a padded staging gap and a partial update of two
nonadjacent layers. Guest page tracking and the NVN swizzle are simulated.

The standalone `python3 tests/run_vk_tsnc.py` harness needs glslc, spirv-val,
Vulkan development headers and a BC-capable Vulkan driver. It also accepts
`DM_VK_TSNC_FILE`. CI fetches Intel's test2.tsnc fixture at the revision below,
checks the LFS SHA-256, and compares ten reference RGB pixels within one 8-bit
code per channel before testing Vulkan. No fixture is shipped in the APK.

## Before enabling game textures

1. Compare the filtered results against native sampling on the target driver
   and verify compatible game shader coordinates, views and descriptors.
2. Verify compression and quality for each proposed texture set. Require correct
   alpha, normal reconstruction, color space, UVs, sampler and mip behavior.
3. Reject sets whose Vulkan memory requirements would increase. Keep native
   images available for incompatible views or changes of ownership.
4. Compare sustained memory, GPU time, frame intervals and image quality on
   the same scene and driver. Lavapipe only checks correctness.

## Reference and attribution

The network layout follows Intel's [TSNC FMA decoder](https://github.com/intel/tsnc/blob/36d994ae983f498a7c32dc63e65a80ea7866103b/include/gpu/tsnc_decompress/tsnc_inference.hlsl)
and [model definitions](https://github.com/intel/tsnc/blob/36d994ae983f498a7c32dc63e65a80ea7866103b/include/gpu/tsnc_shared/tsnc_core.hlsl).

```
Copyright (C) 2026 Intel Corporation

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom
the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
OR OTHER DEALINGS IN THE SOFTWARE.
```
