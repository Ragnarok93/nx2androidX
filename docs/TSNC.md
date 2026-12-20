# Experimental texture compression on Android

Native BC rendering remains the default. No game assets are rewritten. This
branch measures cache requirements and runs an optional decoder test in the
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

A candidate can still be a UI texture, an array, or unrelated to any material.
These counts cannot authorize eviction or replacement. A future substitution
needs a current content check, compatible sampler and view semantics, a verified
material grouping and a way to restore native content on any conflicting use.

## Running the decoder check

Set `DM_VK_TSNC_PROBE=1` in the exported game's runtime environment before
Vulkan initialization. The default is off. Look for `[tsnc]` in the runtime
log. The probe runs once before threaded command recording, with its own
command pool, fence, image and buffer. It respects native BC1 disablement.
A successful run compares 144 values plus padding against a CPU reference
with maximum absolute error at most 0.00001. A failure never selects a
different renderer. A two-second fence timeout leaves the tiny probe resources
alive until teardown to avoid destroying objects that are still in use.

The shader accepts four sampled RGB BC1 latent views, a packed FP32 model
and an output buffer sharing one storage descriptor. The model occupies
7,472 bytes. Each output pixel occupies three vec4s with the final three
components zero. This is a readback test layout. Retaining such full-resolution
outputs during gameplay would consume too much memory. The test uses synthetic
weights and four exact endpoint patterns to isolate packing and inference.
It does not measure compression quality or represent an encoded game material.

Supported network shape is 12 inputs, 32 and 32 hidden units with ReLU and
9 linear outputs. Hidden weights are packed by groups of eight outputs,
then by input. Output weights use twelve padded lanes per input. The buffers
are the fallback model layout after repacking, not a .tsnc file reader.

Run the CPU tests with `python3 -m unittest discover -s tests -p 'test_vk_tsnc.py'`
and `python3 -m unittest discover -s tests -p 'test_vk_bc_residency.py'`.
Run `python3 tests/run_vk_tsnc.py` with glslc, spirv-val, Vulkan development
headers and a BC-capable Vulkan driver. The test compiles the same shader and
probe code used on Android. Lavapipe tests numerical behavior only.

## Before enabling game textures

1. Verify a real encoded fixture against the SDK, including model metadata,
   latent mip selection, color space and normal reconstruction.
2. Identify compatible, read-only texture sets and compare the full latent
   pyramid plus weights with the original BC requirements. Reject expansion.
3. Test shader sampling, explicit LOD, repeat, anisotropy and fallback on
   guest writes. Keep the native path for unsupported bindings.
4. Compare memory, GPU time, p95/p99 frame intervals and image differences
   on the same scene and driver before enabling any substitution.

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
