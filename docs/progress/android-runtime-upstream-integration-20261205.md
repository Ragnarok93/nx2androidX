# Android runtime upstream integration, December 5, 2026

The starting commit was `c4fe414a1bf0c49ea762b23e3c966dd9a5a5cf5c` with tree `5038c1154af0fd526cee066f94c8ca61fb9f9894`. All three December 5 archives identify this runtime and contain 7,051 source-frame records in total. The two FFR captures recorded the BC3 carrier setting through Android properties. The BOTW snapshot used the environment setting and recorded BC4 block attachments at 262×40 and in a 32×32×32 noise volume. All three captures had frame generation and active reconstruction disabled.

| Source | Applicability and implementation | Validation |
| --- | --- | --- |
| [JimVulkan RADV Xclipse `cc87fdf712`](https://github.com/JimVulkan/radv-xclipse/tree/cc87fdf71267dd0acc3b470920a6566a1a46f0be/src/amd/vulkan) | `radv_formats.c` sets environment/property precedence. `radv_image_view.c` composes the BC4-to-BC3 component mapping under the application's requested mapping. The runtime now resolves the startup setting once for the selected RADV device. It keeps BC4 views and guest swizzles and relies on the capability query for backing allocation. | Host environment/property cases and Vulkan BC4 block writeback, component mapping and sampled pixels on llvmpipe. JimVulkan gameplay and proprietary-driver comparisons require device validation. |
| [shirai91/nx2android `8154e714`](https://github.com/shirai91/nx2android/blob/8154e7142de2f76745a8c3e9255e24934fe8bfea/nxnative/dm/android/gfx_vk_tex.c) | Compared the BC stand-in and view-swizzle implementation. The fork already carries that path and additional geometry/range guards. | Vulkan probe includes the BOTW-sized 2D texture, all six mips of the 3D noise shape, and array subranges. |
| [Khronos Vulkan Guide synchronization examples](https://docs.vulkan.org/guide/latest/synchronization_examples.html) | Preserved the GPU-to-host visibility dependency. Completion now follows the submitting slot's copyback requirement and retires the slot after publishing guest-visible writes. | Host completion and copied-pool tests exercise the dependency and retirement ordering. |
| [GameNative `41de9fdb`](https://github.com/utkarshdalal/GameNative/tree/41de9fdb32008ad9203dd6aff54a95170a9d4615/app/src/main/java/app/gamenative/powercontrol), [Android Thermal NDK](https://developer.android.com/ndk/reference/group/thermal), [Android Performance Hint NDK](https://developer.android.com/ndk/reference/group/a-performance-hint) | Adapted the single thermal sampler principle. The existing pressure worker shares one platform thermal sample across consumers. Severe status suppresses optional ADPF workload-increase notifications, restores replay affinity in demand mode and releases automatic KGSL turbo. Light or cooler readings over six seconds permit recovery. Work-duration reports continue. The native replay policy uses the worker's original affinity mask. | Host regressions cover API-unavailable startup, Severe admission, invalid samples, Moderate interruption and recovery. Device thermal gain and scheduler effects remain open. |

The changes implement source behavior and API requirements in the fork's code. No third-party implementation was imported.

The nine FFR replay-slot stalls span 550–606 ms in a snapshot capture. The copyback fix addresses a confirmed race. Causal attribution of the stalls still requires separating GPU wait, host retirement, and snapshot readback on device. The archived trace rings do not contain Android exit reasons. Use ordinary gameplay for sustained pacing and thermal comparisons and targeted snapshots for rendering provenance.

## Sandbox replay validation

Use commit `3052393c89c594d351312ce4c6ddcfce49dc9400` as the control. Compile the production uniform and descriptor-key functions for both revisions with the same host C compiler and `-O2`. Run seven samples per input shape, alternate revision order, and compare median time per operation. Validate the resulting bytes and hashes independently. Measure array accesses in a separate instrumented build to keep counting overhead out of the timings.

| Sandbox workload | Control | Candidate |
| --- | ---: | ---: |
| Uniform shadow, one overlapping write and 31 disjoint trailing writes | 166 accesses, 73.7 ns | 42 accesses, 34.6 ns |
| Uniform shadow, eight overlapping writes and 120 disjoint trailing writes | 660 accesses, 258.7 ns | 180 accesses, 111.8 ns |
| Uniform shadow, one overlapping write and no trailing writes | 11 accesses, 18.1 ns | 11 accesses, 20.3 ns |
| Descriptor key, two uniform buffers | 23.3 ns | 14.5 ns |
| Descriptor key, 12 buffers and four 32-entry image arrays | 1,000.9 ns | 816.1 ns |

Uniform regression tests cover ordered pending and landed updates, disjoint tails, and fence completion during the guest-memory read. Descriptor tests verify the original hash, exact-key matching under forced collisions, dynamic offsets, and submission-epoch boundaries. The slot harness checks that the capture timestamp follows the wait. Real Vulkan raster and BC4 pixel tests cover the software driver's graphics path. These fixtures measure host work and preserve functional coverage. They provide no estimate of mobile frame rates or the cause of the historical FFR stalls.

## Pipeline and pacing sandbox pass

Use commit `184b70b48c0318f02e5127416102356963aac978` as the control. Exercise the old and new production memo with exact graphics keys and a warmed shared pipeline map. Compare seven alternating samples of 262,144 lookups for each shape. Apply the same compiler options and check the pipeline handle returned on every lookup.

| Lookup workload | Shared map alone | Old RADV memo | Candidate memo |
| --- | ---: | ---: | ---: |
| Eight depth variants of one shader pair | 261 ns, 262,144 shared lookups | 300 ns, 262,144 shared lookups | 27 ns, 0 shared lookups |
| 32 mixed shader and raster states | 277 ns, 262,144 shared lookups | 311 ns, 262,144 shared lookups | 54 ns, 24,576 shared lookups |
| 256 distinct shader keys cycling across the cache | 270 ns, 262,144 shared lookups | 297 ns, 242,688 shared lookups | 281 ns, 244,736 shared lookups |

The memo is enabled on all drivers. The lookup index uses more fixed pipeline state, and a replay-owned memo entry provides the last key directly on hits. Full-key comparison, the prewarm file layout, and pipeline ownership claims retain their existing semantics. The 256-key workload shows the cost of enabling the memo on a working set that mostly misses.

The pacing harness advances one admitted source at a time, including a 3× output-ID sequence, repeated window votes, a blocked driver query, and a swapchain reset. Fast polling lasts 300 admitted sources after the vote. An overdue poll resumes at the first source whose clock clears the driver cooldown. The harness measures refresh-query scheduling and preserves the existing display feedback path. It does not reproduce Android compositor timing.
