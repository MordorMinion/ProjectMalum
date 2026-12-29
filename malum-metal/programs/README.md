# Metal for programs on a Mali GPU

WindowServer draws through the [`malum_gpud`](../rwa/README.md) daemon. Every other program gets a Metal device of its own:
`MalumGpudMetal`, the plug-in Metal loads, hands it to `MalumMaliMetal`, which translates shaders and submits work inside the
program, with `libmalum-rwa.dylib` (HakiOS' `air_metal.c` on Mesa's panfrost and [drm-mali](../drm-mali/README.md)). The
kernel lets each program open the GPU through the accelerator's service, which macOS' sandboxes allow.

| File | Role |
| --- | --- |
| `build_programs.sh` | Fetches the driver, applies the patch, builds driver, library and tests. It says what it needs. |
| `dtv-metal.patch` | What Malum changes in DarwinTV's Metal driver, and why. APSL-2.0 like the driver. |
| `rw_null.ll` | A fragment shader that draws nothing, for the driver |
| `stitching.c`, `llvm-c/` | What Core Image asks about kernels made of source text: the reader of [malum-air2v3d](../../malum-air2v3d/README.md), on the bitcode reader of the library |
| `heap.m`, `heap.h` | Heaps, which only keep count, and fences |
| `indirect.m`, `indirect.h` | Indirect command buffers: the commands as words in a buffer that the processor or a shader writes |
| `mesh.m`, `mesh.h` | The buffer between object function, mesh function and draw |
| `accel.m`, `accel_tree.c` | Acceleration structures: what the descriptors say, and the tree of boxes over it. The shaders' side is `air_ray.c` in [0010](../rwa/patches/0010-programs.patch). |
| `reflection.m` | What Metal tells a program about a pipeline's arguments |
| `opengl.m`, `gldrawable.m` | OpenGL's functions and windows, see below |
| `tests/` | Programs that check drawing on the board, see below |

## Install

```bash
MESA_SRC=… WORK=… MACOS_SDK=… OUT=out ./build_programs.sh       # after ../rwa/build_rwa_software.sh with MALI_TOOLS
python3 ../rwa/build_gpud_metal.py --programs out               # the bundle; prints four TRUST= files
```

Pack the kernel image with each `TRUST=` file as `--trust-tool`: Apple's programs load only what the kernel trusts, and use no
GPU otherwise. The bundle belongs in `/System/Library/Extensions` on the System volume, not in `/Library/GPUBundles`:
the sandbox of Safari's GPU process maps code only from there. Image and bundle have to change together.

`malum_app_metal=0` in the boot-args leaves Metal to WindowServer, as before.

## Environment variables

| Variable | Effect |
| --- | --- |
| `MALUM_APP_METAL` | `0`: no device for this program; `1`: one although the boot-args say no |
| `MALUM_PROGRAM_DRIVER` | Path of another `MalumMaliMetal`, for trying a build without a restart. The library is taken from beside it. Apple's own programs refuse it. |
| `MALUM_GPU_LIMIT=N` | No more than N bytes of GPU memory for the program, to test what it does then |
| `MALUM_METAL_LOG=1` | The driver's messages on stderr, not only in the system log (`eventMessage CONTAINS "malum-metal["`) |
| `MALUM_METAL_TRACE=1` | Every draw, dispatch and blit with what is bound to it, and who asked for a command buffer. Slow. |
| `MALUM_METAL_TARGETS=DIR` | With the trace: the render targets after every draw, as raw files |
| `MALUM_METAL_DUMP=1` | Keeps shaders that could not be translated in `malum-air/` in the program's temporary directory; `all` keeps every one |

## Tests

They run on the board, after the driver was installed or with `MALUM_PROGRAM_DRIVER`. The last line is `all good`.

| Program | Checks |
| --- | --- |
| `mtltest`, `mtltest2` | Compute, drawing, depth, stencil, blending, multisampling, mipmaps, IOSurfaces, argument buffers, instances |
| `mtlstat` | Reading texels in a compute kernel |
| `await.swift` | Swift's `await` for a command buffer comes back, after all handlers |
| `mtlpong` | Textures drawn into and read again within a command buffer; two threads that draw |
| `planes` | The planes of video pictures and JPEGs as textures |
| `mtlheap` | Two million triangles in a picture |
| `mtlfetch` | Shaders that read the framebuffer, front faces, strips with restarts, the position of a fragment |
| `blocks` | BC, EAC, ETC2 and ASTC textures, every level of them, against other decoders: `blocks FILE`, with a file that `blocks_reference.py FILE` writes |
| `inflight` | Command buffers that overlap with each other and with the program's own work: order, results, and what they cost |
| `visible` | Visibility results: samples that pass the depth test, counted for a program, and read by a kernel or a copy in the same command buffer and the next |
| `heaps` | Buffers and textures of a heap, its count, fences |
| `parallel` | Several encoders of one pass, on several threads; a store action set late |
| `icb` | Indirect command buffers encoded by the processor and by a kernel: draws, dispatches, ranges, reset, copies |
| `mesh` | Object and mesh functions: grids, payloads, points, lines, culling, clip distances, slices, a draw in several parts |
| `slices` | Drawing into slices, cube faces, 3D planes and levels, colour and depth, and into several slices in one pass |
| `rays` | Intersectors and queries against a calculation on the processor: triangles, boxes, instances, masks, culling, functions of a table, compaction, gaps |
| `tiles` | Tile functions between the draws of a pass, and a picture that is drawn again after a kernel has changed it |
| `views` | Textures that show some levels or slices of another one, as another type, in another format, with other channels |
| `names` | Argument buffers that the program or a kernel fills with addresses and resource numbers, without an encoder |
| `vertices` | Vertex buffers whose stride comes with the draw, for vertices and instances; packed attributes, whole numbers as floats, flat ones |
| `kernels` | Threads that do not fill their threadgroups at barriers, texture buffers, the reflection of pipelines |
| `glsame`, `glold` | OpenGL 4.1 and 2.1 in 27 scenes against Apple's software renderer, in the session of the logged in user; with `THREAD=1` by the multithreaded engine |
| `memory` | 40,000 small buffers, each with its own bytes, and what stays allocated in a program that keeps its finished encoders |
| `rewrite` | A buffer that gets new bytes between two draws, by a blit, a kernel or both, in Metal's memory and the program's own |
| `surfaces` | The texture of an IOSurface made again and again, with views, and that its memory is given back |
| `between` | Buffers that a copy or a kernel changes between two draws into the same picture |
| `pace` | How many pictures a second a window takes with and without vsync, and that the last one stays, in the session of the logged in user |
| `compressed` | Colour buffers that a shader could write to, too, keep every bit when they are drawn, copied, drawn into in part and written by a kernel; what a copy takes |
| `keptstencil` | Depth and stencil that a pass only tests and does not store are there in the next pass, as on Apple's GPUs |
| `gathercmp` | `gather_compare()`, against the four texels read one by one: all comparison functions, offsets, arrays, cubes |
| `order` | Command buffers run in the order of `-enqueue`, whoever commits first, and one that is given up holds nobody up |
| `many` | A shader with 31 textures, as a kernel, a vertex and a fragment function, and with a gap |
| `wholes` | Fragment functions that return whole numbers, into each kind of target of whole numbers, bit for bit |
| `stacks` | Shaders with large arrays of their own in 60 jobs: kernels, vertex and fragment functions |
| `ordered` | `LDAPUR` and `STLUR`, which the kernel imitates, in a buffer: the program and the GPU see what they stored. An earlier kernel stops the machine here |
| `direct` | Files read and written past macOS's cache straight into and out of buffers of the GPU, whose memory is not RAM for XNU on this board: memory, the buffer and the GPU see the same |
| `shortid` | `[[vertex_id]]`, `[[instance_id]]`, `[[base_vertex]]` and `[[base_instance]]` as `ushort` and as `uint`, with and without an index buffer |
| `displaylink` | `CAMetalDisplayLink` hands out drawables, also after its window was covered, in the session of the logged in user |
| `presented` | When each picture of a window was on screen, as `presentedTime` tells the program, in the session of the logged in user |
| `shown` | The kernel's sign that the GPU still writes to a surface: who waits, for how long, and what a killed program leaves |
| `primitives` | All ten kinds of primitive of OpenGL, flat and smooth, from arrays and indices, against the same shapes taken apart; depth ranges; polygon modes |
| `glorder` | An OpenGL window whose pictures show their number as three columns of colour, 6 bits each: to check in a recording of the screen that none is mixed or comes after a newer one. `glorder WORK SECONDS [pause]`; a heavier picture with more WORK; `pause`: every 21st is heavy and followed by a second of nothing, in which it has to be seen |
| `mtlorder` | The same for a Metal window, with `vsync`, `apart` (presented by a command buffer of its own, as MoltenVK does) and `pause`; and that handlers come in order |
| `series` | Dispatches that read what the one before has written, any number of threads in a group, and what 2000 small ones cost |
| `fault` | What comes after a fault of the GPU, also when there is no memory just then: with `MALUM_GPU_LIMIT=67108864` |
| `depthonly` | Pipelines without a fragment function write depth and stencil, as for shadows; the stencil of a texture that has both, read through a view |
| `unstored` | A colour attachment that is not stored holds sums above 1 and below 0 until the pass ends, as SwiftUI's text needs it |
| `samples` | `get_sample_position` against what edges cover, and a fragment function that runs for each sample |
| `arrays` | Arrays of textures, samplers and buffers in an argument buffer, where each thread takes another one |
| `nomem` | Everything is made and used without memory, and has to work when there is some again: with `MALUM_GPU_LIMIT=100663296` |
| `borrow` | 4.6 GB of buffers, more than the GPU has of its own: filled and read by GPU and CPU, new ones empty, and macOS gets its memory back. `borrow MIB` for another amount |
| `locks` | A program that holds locks on Metal's objects while another thread works with them |
| `starts` | Draws that start at a later vertex and instance, with attributes for each vertex and each instance |
| `dualsource` | Blending with a second colour of the fragment function |
| `oldmetal` | Empty inline assembly, which ANGLE has in its loops; with a `.metallib` for an old macOS, each program of it as a pipeline |
| `handlers` | `-waitUntilCompleted` returns after the completed handlers, and one of them may wait |
| `events` | Command buffers that wait for the processor and for each other, and an event that never comes; their times |
| `regid` | Metal finds the device by its registry ID |
| `cifilters` | 24 Core Image filters against the CPU's pictures: `MALUM_APP_METAL=0 cifilters ref FILE`, then `cifilters FILE` |
| `cikernel` | A Core Image kernel made of source text |
| `cgasync` | 41 CoreGraphics operations on the GPU against the CPU, in the session of the logged in user |

`cifilters` and `cgasync` refuse to compare the CPU with itself: Core Image and CoreAnimation choose the renderer without
saying so, and a first version of both passed because both sides used the same one.

## OpenGL

Apple's OpenGL draws with Metal (AppleMetalOpenGLRenderer), and here it does so on the Mali:

- The accelerator service names that renderer (`IOGLBundleName`).
- It has a table for each maker of GPUs of what they can beyond Metal, and picks one by `-vendorName` and `-className`. The one of
  Apple's AMD driver fits: OpenGL's depth from -1 to 1 (`rwa_render_shape.opengl_depth`) and `-setProvokingVertexMode:`. It asks
  `-supportsPrimitiveType:` for the rest, and gets line loops, fans and quads, the last as two triangles each through indices
  that are made once. What it finds missing there it does with a kernel for each draw.
- Its functions are not LLVM bitcode. The library that Metal's compiler service has for them translates them in the program
  itself (`opengl.m`).
- It learns from a pipeline's reflection where to bind what (`reflection.m`).
- For programs with an OpenGL window the driver switches on Apple's multithreaded engine, which translates in a thread of its own
  (`gldrawable.m`). `MALUM_GL_THREAD=0` in the environment leaves it to the program.
- A window's pictures are IOSurfaces that the driver makes (`gldrawable.m`) and the kernel hands on to SkyLight, which copies
  them into a `CAMetalLayer` of the window (`malum-kext/accel_surface.cpp`).

## Limits

- `-commit` waits for the GPU when the command buffer draws into an IOSurface that is not a drawable's: whoever looks at
  the surface does not ask the command buffer. It does not wait if the program has added a scheduled handler, as WebKit does
  for WebGL. Those handlers run when the GPU is done, because presenting is one.
- But for a `CAMetalLayer` without vsync they run at once (`-dtvTellScheduled`), or the program would have to wait for its next picture. The
  window server waits as below. Not when the pictures take more than 12 ms, when an earlier command buffer's handlers still wait, or when the
  GPU writes to a surface that somebody else looks at. A picture that took more than 40 ms after it was shown is drawn once more (`present.m`),
  and for ten seconds the handlers run late again.
- It does not wait either for the finished picture of an OpenGL window, which AppKit hands to the window server at once. The
  driver tells the kernel that the GPU still writes to that surface (`-dtvShowLater`, `MALI_SURFACE_WRITING`), and
  `malum_gpud` waits for the end of it, 50 ms at most, before its drawing goes to the GPU. The driver knows the case by the
  caller, `-[NSIOAccelSurface frontBuffer]` with its size in 26B131: another macOS version may need another number, and until
  then the program waits as before. It also does when its pictures take more than 40 ms (`-dtvPictureTook:`): two of them are more
  than the 50 ms, and then an older picture would come after a newer one.
  A single picture that took longer is drawn once more when it is done, or a program that stops after it would leave an older one on the
  screen (`malum_watch_opengl()` in `present.m`: the window's layer is found by its `NSOpenGLContext`, which draws with `-flushBuffer`).
- `-commit` returns before Mesa has the work: a thread of its own hands it over (`rw_commit_thread()`), and what comes while the
  GPU is busy goes to it together (`-dtvStaysOpen`). `MALUM_METAL_SYNC=1` in the environment does it in `-commit`.
- The GPU does all of a program's work in one order, so a queue that is far ahead would hold up the others. `-commit` waits when
  there is too much of its own queue's (`-dtvEnter:`), not for a number of command buffers: OpenGL has a thousand small ones for
  a picture. Of the pictures of an OpenGL window two are on their way at most, or the window server falls behind.
- The memory of an IOSurface stays with the GPU for a second after its last texture is gone, for the next one: AppKit makes the
  texture of an OpenGL window anew for each picture (`rw_spare_keep()`).
- A command buffer that waits for an event nobody sets ends with an error after ten seconds.
- An array of descriptors in an argument buffer has at most 32 elements, and an argument buffer 64 members.
- An argument buffer can hold addresses and resource numbers, but a shader cannot follow a pointer out of memory any further.
- No ASTC with HDR values, no PVRTC, no sparse textures, no counter samples.
- Tile functions run as kernels with the pass's attachments as images. Explicit imageblocks do not reach the fragment functions,
  and threadgroup memory does not outlive a dispatch.
- Rays are traced by ordinary shader code, five million a second in a small test, and structures are built by the processor when
  the command buffer runs. No curves, motion, data of primitives or instances of instances, and an intersection function table
  is bound by itself, not out of an argument buffer, and holds no visible function tables.
- Object and mesh functions run as kernels, since the GPU has no stages for them. The driver waits for an object function
  before it goes on, to learn how much its mesh functions will make. They take no function tables, and pipelines have no
  reflection. Indirect command buffers hold no mesh draws and no patches.
- The processor sees the memory of a buffer without its cache. Reading much of it takes long: `rays` took 23 s on it and takes 3 s
  on a copy.
- The GPU has no polygon modes. `-setTriangleFillMode:` is done with new indices for lines or points, written by the processor,
  and those are drawn whichever way the triangle faces.
- OpenGL: tessellation runs with one level for every patch, and only the first viewport is used.
- The reflection of a pipeline has no members of structs, and argument buffers have no names in it.
- A kernel with a barrier in a loop or a branch is refused when its threads do not fill their threadgroups: this GPU would wait
  for the missing ones.
- No vertex attributes in RGB9E5: this GPU reads them wrongly.
- Resources of a heap have memory of their own, also where a program lets them overlap.
- An IOSurface whose rows are not a multiple of 64 bytes is copied for the GPU and back.
