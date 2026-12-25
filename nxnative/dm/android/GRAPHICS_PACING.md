# Standalone game: in-game Pacing controls

The game menu now includes a **Pacing** tab in addition to Gamepad,
Game and Graphics. These settings are stored in the standalone port's
`settings.txt`, independently of game save data.

## Fixed source-frame targets

**Frame rate** cycles through 30, 40 and 60 FPS. Only games with a
validated Unreal `t.MaxFPS` / `rhi.SyncInterval` build-ID pair in
`host/hle_fpslock.c` support this live mode. Changing the value updates
the game's CVar copies on subsequent presents and sets the matching
NVN/Android pacing deadline; it does not create missing game frames.

* 30: 33.333 ms / source frame
* 40: 25.000 ms / source frame. Standalone Vulkan requests 40 FPS when LSFG is
  off so Android can select a compatible mode, such as 120 Hz for three
  refreshes per frame. With LSFG active, the request follows its output rate.
* 60: 16.667 ms / source frame

The selected mode bypasses the host's automatic 60→40→30 rate
downshift. It **does not** guarantee that a CPU- or GPU-bound game can
reach the chosen rate. LSFG generated frames are displayed and counted
separately; they do not alter the real source-frame budget.

## Internal resolution

Open **Graphics → Internal Resolution** in the standalone game's pause menu.
Use the touchscreen or press left and right on the controller. Each step
changes the target width and height by five percentage points.

* **Off** keeps the game's original dimensions. This is the default.
* **Fixed** shows one **Fixed Scale** slider from 75% to 200%.
* **Adaptive** shows **Minimum Scale** and **Maximum Scale** over the same
  range. They start at 75% and 100%. Moving either past the other brings
  the other limit to the same value. Fixed and Adaptive share the upper
  setting. When both limits are equal, entering Adaptive reopens the range
  down to 75%. A fixed 75% opens 75–100%. Older limits below 75% rise to 75%.

Select the source target under **Pacing → Frame rate**. If the game has no
validated frame-rate hook, Adaptive changes that row to **Adaptive target**.
Choose 30, 40 or 60 FPS there. This separate preference sets the resolution
budget only and leaves the guest clock and frame limit unchanged. It defaults
to the configured target when one exists, otherwise 60 FPS.

OpenGL ES games use the same controls for their default window framebuffer.
The runtime estimates rendering cost through the existing GL completion wait.
It excludes Vulkan presentation, ignores long slot waits and treats time before
swap as potential CPU work. Game-owned offscreen buffers retain their sizes.

| Original render target | 75% | 100% | 150% | 200% |
| --- | --- | --- | --- | --- |
| 1280×720 | 960×540 | 1280×720 | 1920×1080 | 2560×1440 |
| 1920×1080 | 1440×810 | 1920×1080 | 2880×1620 | 3840×2160 |

The renderer applies changes at source-frame boundaries. It scales eligible
Vulkan color and depth attachments and compatible compute dispatches before
presentation. The game's own render size can change with the scene or docked
mode. Output resolution, reconstruction and LSFG flow resolution are separate.

**Diagnostics → Recorded scale** shows the requested percentage and how many
raster passes were recorded at a scaled size. Private color and depth targets
round each axis to the nearest physical pixel. Shared images need a nearby
aspect-preserving size for shader coordinates or compute alignment. The
renderer allows up to 2.5 percentage points of adjustment. Unsupported
formats, unverified image lifetimes, missing shader metadata and failed
allocations keep the affected group at native resolution. **No scaled passes**
means no scaled raster work was recorded for that frame.

At 200%, a target has four times as many pixels. Supersampled images share
a 256 MiB limit including retired allocations awaiting their fences.
Reductions retain the 64 MiB limit. Private targets reduce raster work but
add allocations alongside native images. They can also require copies, so
a reduction in total memory or frame time depends on the workload.
The separate 64 MiB native restoration reserve remains unchanged.

Adaptive starts at the upper limit. At 30, 40 or 60 FPS it steps down after
12 net GPU misses above 95% of budget. When CPU work uses 90–100% of the
budget, the GPU must exceed the full budget to count as a miss. The scale
can recover after 60 consecutive frames below 70% GPU and 90% CPU load,
subject to recovery checks. Missing timings and CPU work at or above the
budget reset the counters. Generated frames never count as source frames.
Without a recognized frame budget it holds the upper limit.

Explicit engine overrides such as a non-default `DM_RENDER_SCALE` or active
`DM_DYN_SCALE` take precedence to avoid double scaling. These legacy controls
still require a compatible engine hook. Vulkan scaling uses the standalone
renderer independently of those hooks.

## Verification

The regression suite includes `test_live_graphics_policy.py`,
with a compiled native C test for hysteresis and floor/ceiling
behavior. GitHub Actions also compiles/links the Android host and builds
the installer. Physical-device gameplay still needs to verify pacing,
GPU timing, pause/resume, scene transitions and memory pressure.

Use **Update runtime** for compatible standalone exports. This change
does not modify the guest rewriter or shader format. Private raster targets use the existing
fragment scale slot. Shared scaled textures require RSCL reflection. Older
bundles without that metadata need a shader rebuild for those mappings.
