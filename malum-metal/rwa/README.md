# `malum_gpud`: Metal through Mesa's Gallium drivers

For boards whose GPU `MalumV3DMetal` cannot drive, such as the RK3588's Mali-G610. The Pi 5 used this path until December
2026; its own plug-in has replaced it there.

`build_gpud_metal.py` builds the plug-in from `MalumGpudMetal.m`: `build/malum-metal/MalumGpudMetal.bundle`, for
`/Library/GPUBundles`, or `/System/Library/Extensions` when it also serves Safari. The kernel's accelerator service (`malum-kext/accel_rk3588.cpp`, boot-arg `malum_cpu_gfx=1`) names it.

The arm64e plug-in sends render commands to the arm64 `malum_gpud` daemon. The daemon
links the MIT-licensed HakiOS Metal-over-Gallium AIR library (Copyright © 2026 HakiOS
contributors), ported to Mesa by DarwinTV, and uses Gallium V3D through [libdrm-xnu](../drm-xnu/README.md).
See [AIR tools and licensing](../air/README.md) for the source. When both ends negotiate explicit
texture releases, the daemon keeps offscreen render targets across presents until their Metal
textures are released. Older peers use the original wire behavior.

The messages are described in [malum_gpu_proto.h](../malum_gpu_proto.h). They start on two named pipes, because
WindowServer's sandbox allows files but no sockets, and go on in a ring buffer in shared memory if both ends know it.
A new plug-in must be in the trust cache of the kernel image: WindowServer does not load it otherwise.

## Without a GPU driver (CPU rasterizer)

For the RK3588 the daemon can also use the Mali GPU, see [drm-mali](../drm-mali/README.md); the settings below apply to both.

For boards whose GPU has no driver, `build_rwa_software.sh` builds the daemon with Mesa's llvmpipe,
after `build_llvm_macos.sh` has cross-built LLVM. Start it with `RWA_SOFTWARE=1`, and WindowServer once its log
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
for the daemon and is complete after a while. `mk_manifest.py` makes a first one from what the plug-in records in
`/private/tmp/malum_shaders`. Only pipelines with functions of CoreAnimation's library can be learned, and of SkyLight's if
the daemon has that as its third argument, as in `desktop/`: WindowServer fills and shrinks a few pictures with those. They have
no label, so the plug-in makes one of the functions' names and what is in the descriptor.

Mesa's disk cache (`MESA_SHADER_CACHE_DIR`) keeps the functions twice: translated from AIR to NIR, which is nearly all of the
work, and compiled for the GPU. Its keys have the build in them, so the first start after an update fills it again: 16 seconds
for 415 pipelines on an RK3588, 2.6 later. Programs that use Metal keep theirs in `~/.cache/mesa_shader_cache`.

To start the desktop at boot, install `desktop/`: `start-desktop.sh` (mode 755) and `gpud.plist` in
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
no refusals. Metal for programs other than WindowServer: [programs](../programs/README.md), for Mali GPUs only.

`MALUM_GPUD_RECORD=FILE` in the daemon's environment appends every message to that file, for finding a drawing fault
later on another machine. It grows by hundreds of megabytes during a login and holds what was on the screen.

## Video

A decoded picture is an IOSurface with one plane for brightness and one for colour. Apple's texture units read it as RGB,
and CoreAnimation's shaders expect that. Mesa's do not, so the plug-in describes the picture in `MG_YCBCR`, with the
conversion from [ycbcr_target.h](../ycbcr_target.h), and the daemon makes an RGB texture of it in a pass with
`ycbcr_frag.ll`. The GPU reads the planes where the decoder has left them, after the plug-in has written back the CPU's
caches; without a GPU driver, or with rows that do not start at a multiple of 64 bytes, they are copied. This covers the
two-plane formats of that header, with 8 and with 10 bits.

`ycbcr_frag.ll` is Metal's intermediate language as LLVM text: the build makes the daemon's copy with `llvm-as`.

The CPU decodes. On an Orange Pi 5 Plus 1080p at 60 pictures a second runs without losses in Safari and QuickTime Player,
in a window and full screen, and the daemon takes 15% of one core for it. Safari does not start HLS streams while
`com.apple.lskdd` is enabled, see [DAEMON-DIET.md](../../docs/DAEMON-DIET.md#lskdd-and-protected-video).

## Pictures of other programs

The window of a program that draws with the GPU is an IOSurface. The plug-in names it to the daemon (`MG_SHOWN`), and the GPU
reads it where it is, after the plug-in has written back the CPU's caches. The daemon knows from the kernel whether the GPU still
draws into it (`MALI_SURFACE_WRITING`) and waits for that, 50 ms at most, before its own drawing goes off. A copy would be made too
early. Surfaces with several planes, with rows that do not start at a multiple of 64 bytes or that the GPU driver refuses are copied.

On a Mali WindowServer does not wait for its own finished picture: the display does. So the surfaces in it stay in use until
the daemon clears `reading` in the shared memory, or their programs would draw into them while the GPU still reads.

## Programs other than WindowServer

They get no Metal device from this plug-in. Most of macOS then draws with the CPU by itself, but Core Image gives no
context at all, and what it should have drawn is missing: small icons that macOS composes from a symbol and a colour, in
System Settings for example. So the plug-in, which is loaded into every program that asks for a device, switches Core Image
in that program to its own CPU renderer. `MALUM_NO_CI_CPU=1` in a program's environment leaves it out. Programs whose
sandbox keeps them from reading `/Library/GPUBundles`, such as Safari's page processes, are not reached.

macOS keeps finished icons, empty ones too. After installing this plug-in over an older one, move the contents of
`/Library/Caches/com.apple.iconservices.store` and of `com.apple.iconservices` in each `/private/var/folders/*/*/C` away
once and restart.
