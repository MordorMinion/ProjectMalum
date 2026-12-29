# Mali graphics: this port's code and kuudori's

Compared on 29 December 2026 by reading [#107](https://github.com/Cam396/ProjectMalum/pull/107) at `26dde21c`; nothing of it was run here. This port's side is what runs on the Orange Pi 5 Plus.

**Result: for the main project kuudori's structure, and into it what this port has found out about Mesa.** This port's own Metal driver stays in this fork until the other one can do as much.

| Part | kuudori | Here | Better for the main project |
|---|---|---|---|
| Metal for WindowServer and programs | One: the main project's `MalumV3DMetal.m`, with Mesa behind it in the same process | Two: a plug-in that sends its work to `malum_gpud`, and DarwinTV's driver with 5,000 lines of changes for programs | **kuudori's.** DarwinTV's is APSL and [not wanted there](https://github.com/Cam396/ProjectMalum/pull/57) |
| What is shown to work | The desktop, on an earlier state; host tests | The desktop, OpenGL, [eight games](performance.md) and 30 programs; 58 driver tests on the board | Here. The tests are this port's own and MIT, and call Metal only, so they can go along |
| Kernel: queues, one client's fault and the others | A scheduler of its own over 7 slots, tested against a model on the PC, with quarantine of memory | One group for each client at Panthor's interface, tested on the board | To be decided by a run on a board. kuudori writes it for the main project |
| libdrm for Mesa | Made from this port's `malum_drm_mali.c` and split into four files; maps shared by Mesa and Metal | `malum_drm_mali.c` | kuudori's: it goes on from here |
| Power, firmware, page tables, HDMI | Being written new | Run, but come partly from GPL drivers | kuudori's |
| Changes to Mesa | 9 patches for 26.3.2 | 18 patches for `dba445e` | Both: below |

## Mesa, patch by patch

**Found by both, with the same cure:** textures that nobody bound (0002 here, 0003 there), the sampler for `texture.read()` (0009, 0003), the format of attachments that are not stored (0013, 0003), IOSurfaces (0005, 0002).
Two that did not know of each other came to the same: good evidence that these are right.

**Only here, and kuudori's needs them as well,** as they are faults or limits of Mesa on this GPU and not of one Metal driver:

| Patch | Without it | Test in `malum-metal/programs/tests/` |
|---|---|---|
| 0015 first instance | Each draw begins with instance 0: icons of Chrome and Steam drawn from the data of others | `starts.m` |
| 0010 checksums | A picture that a shader changed comes back as it was | `tiles.m` |
| 0016 stencil of a pass that is not stored | The Witcher 2 lights its whole picture wrongly. OpenGL only | `keptstencil.m` |
| 0018 one buffer of stacks | 76 MB for each batch: Total War: ATTILA 14 instead of 20 pictures a second | `stacks.m` |
| 0014 freed buffers | Gigabytes stay with a program that has stopped drawing | `borrow.m` |
| 0017 tiles and AFBC | A copy of 1280x720 in RGBA16F takes 1.4 ms instead of 0.55 | `compressed.m` |
| 0012 copies between draws | 88 passes for a picture of OpenArena instead of 16. OpenGL only | `between.m` |
| 0007 sandbox | Safari's GPU process gets no screen from Mesa | Safari |
| 0008 larger tiler heap | 4 of 45 runs with two programs drew wrongly | `mtlheap.m` |
| 0004, 0006 reading back, mappings | Slower | |

0011 (many small jobs) belongs to 0012 and is for the same games. 0003 (compile time) has a part that kuudori's does not: the search for the blocks of a loop.

**Only there:**

| Patch | Tried here |
|---|---|
| 0006 no trace jobs | No difference: vkQuake 341 to 345 with and 342 without, Doom 3 102 with and 103 without |
| 0004 compute only when it is needed | Not for this port: a program that draws beside another one's compute kernels had 471 and 472 pictures a second with it, 490 and 497 without; the kernels 55 instead of 53 a second. kuudori's desktop computes and draws in one queue, where it cured a jam |
| 0005 mipmaps in rows, 0008 packed shaders, 0009 shaders from any thread | Not tried; they apply to this port's Mesa without a change. 0008 is worth a look for programs with many shaders |

## What a Mali needs from the shared Metal driver

From kuudori's `plugin.patch`, which has 64 places with `#ifdef`, and from what programs needed here. It applied to `main` of 29 December without a change.

1. **Memory through the back end.** Mapping, unmapping, making, freeing: Mesa maps the same buffers, and IOKit has one mapping for both
2. **Cache maintenance for a range,** and a note of what is clean. The Mali does not see the processor's caches. On V3D it is one call for a whole buffer
3. **Waits by what is done with a buffer:** the processor may read what the GPU only reads. And one before memory is freed
4. **Every draw through the shaders.** There is no fixed compositor (`mfws_*`) and no TFU: copies, conversions of video and the last pass to the screen come from the back end
5. **A program's own memory** (`newBufferWithBytesNoCopy`) in place, if the back end can
6. **What the device can do** from the back end: names, samples, threads, formats, memory
7. **The end of a command buffer on another thread,** and showing a picture tied to the swap, not to a place in memory that never changes
8. Later, for programs: textures with several samples, combined depth and stencil, draws with a first instance through the back end's own path, and indirect draws whose numbers the GPU has just written
