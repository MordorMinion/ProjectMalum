# `malum-metal` — Native macOS `Metal.framework` Driver & VideoCore VII 16-QPU Engine

`malum-metal` implements a native macOS 27 `Metal.framework` GPU plugin (`arm64` + `arm64e` universal binary) backed directly by physical **Broadcom VideoCore VII (`V3D 7.1.7`, 16-QPU @ 1.0 GHz)** silicon via `malum-kext`.

## Build

From the repository root, on Pi OS (`sudo apt install clang lld`) or any Linux/macOS host with clang and LLVM's `ld64.lld`:

```bash
python3 malum-metal/build_malum_metal.py
```

This writes `build/malum-metal/MalumV3DMetal.bundle` and prints both slices' CDHashes. Pass `build/malum-metal/MalumV3DMetal.bundle/Contents/MacOS/MalumV3DMetal` to `malum_pack.py --extra-bins` so the plugin is in the trust cache, and install the bundle in `/System/Library/Extensions` and `/Library/GPUBundles` on the target.

## Architecture

| File | Role |
|---|---|
| `MalumV3DMetal.m` | Complete Objective-C Metal 3/4 runtime (`MTLDevice`, `MTLCommandQueue`, `MTLCommandBuffer`, `MTLRenderCommandEncoder`, `MTLComputeCommandEncoder`, `MTLBlitCommandEncoder`, `MTLTexture`, `MTLBuffer`, `IOSurface` zero-copy import, SkyLight/QuartzCore/CompositorMetal SPIs, batched single-pass `WindowServer` compositor) |
| `v3d71_hw_engine.h` | Bit-exact V3D 7.1.7 hardware CLE (`CT0` Tile Binner + `CT1` Tile Renderer) & CSD Compute engine using Mesa's official `v3d_packet_v71_pack.h` (`V3D_Z_CLIP_MODE_ZERO_TO_ONE`, 32-bit float Z-buffer, hardware backface culling, hardware premultiplied/straight alpha blending, `64×64` supertiles, `clipper_xy_granularity = 64.0f`) |
| `gen_v3d71_shaders.cpp` | Compiles our 29-program core QPU shader suite directly through Mesa's Broadcom V3D 7.1.7 compiler (`v3d_compile` + `v3d_compute_vpm_config`) at 4× thread occupancy with 0 register spills |
| `v3d71_shaders_gen.h` | Generated 64-bit V3D 7.1.7 QPU machine code & uniform streams for 2D Solid, 2D Bilinear BGRA8, 2D Bilinear RGBA16Float→sRGB, 2D 2-Plane `RGB10A8_2P_XR10`, 2D 5-Tap Liquid Glass Blur, 3D Blinn-Phong Lit, 3D Blinn-Phong Textured, and CSD Compute (`cs_saxpy_f32`, `cs_fill_u32`) |
| `malum_v3d_3d_game.m` | Native `Metal.framework` 3D hardware showcase & benchmark (rotating 3D torus + bilinear-textured cube + orbiting Z-buffered spheres + Liquid Glass HUD at `1280×720` and `1920×1080`) |
| `build_malum_metal.py` | Freestanding cross-compiler (`clang` → `ld64.lld` → `arm64e` USERLAND24 chained-fixup converter → universal fat Mach-O + ad-hoc `CDHash` generator), output as `build/malum-metal/MalumV3DMetal.bundle` |

## WindowServer Gallium path

The arm64e plug-in sends render commands to the arm64 `rwa/malum_gpud` daemon. The daemon
links the MIT-licensed HakiOS Metal-over-Gallium AIR library (Copyright © 2026 HakiOS
contributors), ported to Mesa by DarwinTV, and uses Gallium V3D through [libdrm-xnu](drm-xnu/README.md).
See [AIR tools and licensing](air/README.md) for the source. When both ends negotiate explicit
texture releases, the daemon keeps offscreen render targets across presents until their Metal
textures are released. Older peers use the original wire behavior.

The messages are described in [malum_gpu_proto.h](malum_gpu_proto.h). They start on two named pipes, because
WindowServer's sandbox allows files but no sockets, and go on in a ring buffer in shared memory if both ends know it.
A new plug-in must be in the trust cache of the kernel image: WindowServer does not load it otherwise.

### Without a GPU driver (CPU rasterizer)

For the RK3588 the daemon can also use the Mali GPU, see [drm-mali](drm-mali/README.md); the settings below apply to both.

For boards whose GPU has no driver, `rwa/build_rwa_software.sh` builds the daemon with Mesa's llvmpipe,
after `rwa/build_llvm_macos.sh` has cross-built LLVM. Start it with `RWA_SOFTWARE=1`, and WindowServer once its log
says `warmed`: draws that arrive before that are refused, and CoreAnimation does not repeat them.

Set these for WindowServer (`launchctl setenv NAME 1` before it starts):

- `CA_DISABLE_GENERIC_SHADERS`: otherwise CoreAnimation draws with its general shader (`…_Xghfc`) until a specialised
  one is ready, and llvmpipe needs longer to compile that one than the plug-in waits for a reply. Leave the `_Xghfc`
  pipelines out of the manifest.
- `CA_DISABLE_BACKDROP_COMPUTE`, `CA_DISABLE_COMPUTE_BLUR`, `CA_DISABLE_COMPUTE_CLASSIC_VAR_BLUR`,
  `CA_DISABLE_COMPUTE_COPY_BASE_MIP`, `CA_DISABLE_COMPUTE_DOWNSAMPLE_BLUR`, `CA_DISABLE_LUMA_COMPUTE`: the daemon runs no
  compute kernels. With these CoreAnimation blurs with render passes; without them blurred areas hold garbage.

The manifest lists the pipelines that the daemon compiles before the first picture. It learns others when they are first
used: the plug-in describes them, the daemon adds them to the manifest (`learned …` in its log), so it has to be writable
for the daemon and is complete after a while. `rwa/mk_manifest.py` makes a first one from what the plug-in records in
`/private/tmp/malum_shaders`. Only pipelines with functions of CoreAnimation's library can be learned.

To start the desktop at boot, install `rwa/desktop/`: `start-desktop.sh` (mode 755) and `gpud.plist` in
`/usr/local/malum/` next to `malum_gpud` and the manifest (`pipelines.txt`), and `org.malum.desktop.plist` in
`/Library/LaunchDaemons/`, all owned by root:wheel. Disable WindowServer once with
`launchctl disable system/com.apple.WindowServer`; the script sets the variables above, waits until the daemon has
compiled the manifest, and then starts it. If the daemon is not ready after five minutes there is no desktop; the reason
is in `/var/log/malum-desktop.log` and `/tmp/gpud.log`.

`gpud.plist` keeps llvmpipe's compiled shaders in `/usr/local/malum/cache` (`MESA_SHADER_CACHE_DIR`; make the directory
first, owned by root). They belong to one build of the daemon: after an update the first login compiles them again. On
the board above, with 130 pipelines, the daemon is ready 6.7 s after its start instead of 30.7 s, and draws that took
more than 200 ms during a login went from 76 (47 s in all) to 12 (16 s).

Tested on an Orange Pi 5 Plus with macOS 27.2.1: login window, menu bar, Dock, widgets and one application window, with
no refusals. Known faults: the default (video) wallpaper stays black (a still picture works). Not tested: longer use,
video, applications that use Metal themselves.

`MALUM_GPUD_RECORD=FILE` in the daemon's environment appends every message to that file, for finding a drawing fault
later on another machine. It grows by hundreds of megabytes during a login and holds what was on the screen.

## Hardware Pipeline Features

- **Real Hardware 3D:** Perspective-correct bilinear texturing, per-pixel Blinn-Phong specular lighting, hardware 32-bit float Z-buffer (`EARLY_Z_DIRECTION_LT_LE`), hardware backface culling, and hardware alpha blending.
- **Batched Single-Pass Hardware Desktop Compositing:** Composites `BGRA8` 4K wallpaper, `RGBA16Float` HDR Dock icons (with hardware linear→sRGB gamma), 2-plane `RGB10A8_2P_XR10` Finder windows/shadows, and solid fills inside batched single-syscall `SUBMIT_CL_BATCH` passes directly from zero-copy `IOSurface` memory.
- **Hardware Compute (`MTLComputeCommandEncoder`):** Dispatches 16-QPU SIMD16 compute kernels directly on VideoCore VII CSD (`Selector 6`).
