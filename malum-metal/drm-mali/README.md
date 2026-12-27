# Mesa's panfrost on the RK3588's Mali-G610

`malum_gpud` can draw with Mesa's Gallium driver `panfrost` instead of a CPU rasterizer. panfrost expects Linux' Panthor
driver behind libdrm; here `malum_drm_mali.c` answers the calls it makes and passes them to the service `MalumMali`
(`malum-kext/mali_rk3588.cpp`, interface in `malum-kext/mali_uapi.h`).

| File | Role |
| --- | --- |
| `malum_drm_mali.c`, `include/xf86drm.h` | The part of libdrm that panfrost uses: Panthor's ioctls, buffer mapping, sync objects |
| `iokit_min.h`, `libIOKit.tbd` | IOKit declarations for the Zig toolchain, which has none |
| `mali_selftest.c` | Checks the service without Mesa; `fault` as argument adds a page fault |
| `mesa-patches/` | Changes to Mesa: build on macOS, a page fault with unbound textures, compile time, drawing into IOSurfaces, fewer calls of IOKit, a sampler of its own for texel fetches, the format of attachments that are not stored, freed buffers that go back, checksums of tiles that a shader has changed, many small jobs in one, work that is lost, copies between two draws of a pass, draws that start at a later instance |

Build: `../rwa/build_rwa_software.sh` with `MALI_TOOLS`; it says what it needs. The result runs as root.

Start: boot with `malum_mali_mem=` (see `malum-kext/README.md`) and an image packed with
`pack_rk3588.py --high-memory --gpu-memory 0xc6000000 --gpu-borrow 0x180000000`. The programs are not signed, so macOS runs them only if they were given to
`pack_rk3588.py` with `--trust-tool`. Then:

```bash
./mali_selftest fault        # last line: 0 failed
./mali_tri /tmp/tri.ppm      # last line: PASS: Mesa gallium panfrost triangle
```

For the desktop, install `malum_gpud` as `/usr/local/malum/malum_gpud.mali` and `../rwa/desktop/gpud-mali.plist` beside
`gpud.plist`: `start-desktop.sh` uses them when the service is there, and the CPU daemon otherwise. Make
`/usr/local/malum/cache-mali` first, owned by root.

Buffer handles are a program's own and small, as on Linux. With the service's numbers, which count the buffers of all programs,
Mesa went through a table of thousands of empty places for every job, which was half of the time a small one took.

Limits: 32,768 buffers, 128 command queue groups and 135 address spaces for all programs together. The firmware runs 8 groups at a time and
the hardware has 7 address spaces to spare, so an idle group gives its place to one that has work. A tiler heap
begins with 8 MiB and grows to 512 MiB, by up to 16 MiB at once, but not into the last 256 MiB of the memory for buffers.
The driver has no interrupts: while there is work, a thread of the kernel looks every millisecond what the firmware asks for.
A heap that may not grow makes the job draw its picture in several passes; with two such programs at once some jobs stand
still and are given up after 5 s (`mtlheap` with `pan_csf_max_chunks=4` shows it). No compute through `malum_gpud`.

Of other processes' memory the GPU only reaches IOSurfaces: `MALI_BO_IMPORT` takes a surface's number and the process that
made or uses it. The daemon draws the display's buffers that way, straight into WindowServer's memory. The kernel lets
only root open that service. Other programs open the accelerator's service with `MALI_CLIENT_TYPE` instead
(`mali_uapi.h`): there a client reaches surfaces of its own process only, and with `MALI_BO_USER` its own memory. The daemon passes on what WindowServer tells it, so its files in `/private/tmp` belong to
`_windowserver` with mode 600.
