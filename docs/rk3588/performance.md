# macOS and Linux on the same Orange Pi 5 Plus

![fastfetch in macOS's Terminal: macOS 27.2.1, host Orange Pi 5 Plus, GPU Arm Mali-G610](images/fastfetch-macos.webp)

![fastfetch in a terminal of Weston: Debian, Linux 7.3.11, the same board](images/fastfetch-linux.webp)

Pictures per second, Linux on 26 December 2026 and macOS on the 29th, the same 16 GB board with a heatsink and a fan, the GPU at 1000 MHz on both:

| Game | Window | Linux | macOS | macOS / Linux |
|---|---|---|---|---|
| Doom 3's demo, a recorded tour of 28 places (dhewm3 1.5.5) | 1280x720 | 138 | 101 | 73 % |
| OpenArena, recorded match, OpenGL 1 renderer | 1280x720 | 172.9 | 143 | 83 % |
| OpenArena, recorded match, OpenGL 2 renderer | 1280x720 | 61.2 | 53.1 | 87 % |
| SuperTuxKart 1.5, its benchmark, Vulkan | 1280x720 | 105 | 84 | 80 % |
| SuperTuxKart 1.5, its benchmark, OpenGL | 1280x720 | 91 | 62 | 69 % |
| vkQuake 1.37.0, demos 1 to 3 of the free Quake 1.06, Vulkan | 1280x720 | 125, 125, 121 | 135, 143, 132 | 110 % |
| the same, demo 1, without its ambient occlusion (`r_ssao 0`) | 1280x720 | 391 | 342 | 87 % |
| Luanti, standing at the start of one world, view range 200 | 1024x600 | 202 | 147 | 73 % |

The day before, with 786 MHz in Linux and 750 MHz in macOS, these were 173, 60.2, 87.9, 78.5 and 205 for Linux and 112, 44.0,
61.5, 37.0 and 104 for macOS, without Doom 3. The faster clock helps SuperTuxKart; the processor limits the others.

The display shows 60 pictures a second. That is no limit for a program with vsync off, as the first row says; Linux drew the
faster ones without showing each.

What was the same: the size of the window, the settings files (compared after the runs: no difference in the 379 variables of
OpenArena and the 47 video settings of SuperTuxKart), vsync off, no sound in OpenArena. The big cores run at 2.15 to 2.18 GHz on
both, measured with a loop of additions; Linux calls it 2.4.

What was not:

- Linux had all eight cores, macOS the four Cortex-A76 and three Cortex-A55, four since 27 December, which only help when those have no time left.
  It has the fourth since; Doom 3 and vkQuake are as fast with it.
- Linux is Debian sid of that day: Linux 7.3.11, Mesa 26.3.3, Weston 16.0.2, with the games in memory. macOS is 27.2.1 (26B131)
  with this port's driver on Mesa dba445e, and has its whole desktop beside the game.
- Luanti is 5.18.1 in macOS and 5.15.2 in Debian. OpenArena's engine is ioquake3 2d3151f, compiled on the board, and Debian's
  snapshot of 19 July 2026.
- vkQuake is compiled on the board for macOS and Debian's package in Linux, both 1.37.0. The one for macOS asks for three pictures of
  its window instead of two (below), and its Vulkan is MoltenVK 1.4.2 on this port's Metal. Multisampling is off on
  both: in Linux the game says "AA disabled" whatever `vid_fsaa` is, so there is nothing to compare it with. (An earlier version of
  this page did.)
- One run for most numbers in Linux. In macOS two for OpenArena and vkQuake's three demos, three for Doom 3, one for SuperTuxKart and Luanti, and nine for
  vkQuake without ambient occlusion, of which this is the median: 319 to 343. The runs of the other games differ by 2 to 4 %. macOS needs a minute and a half after logging in before they do.
- dhewm3 lets no picture begin before its next sixtieth of a second, a timedemo included: 57.7 for Linux in any window. Both
  numbers are with `timescale 10`, which makes that a six hundredth.

## Where the time goes in macOS

- **OpenGL has a second thread** since 26 December. Half of the main thread of Doom 3 was Apple's translation of OpenGL to Metal, which
  Apple's OpenGL can do in a thread of its own if a program asks for it. The driver asks for programs with an OpenGL window
  (`malum-metal/programs/gldrawable.m`; not with `MALUM_GL_THREAD=0` in the environment): Doom 3 went from 81 to 93, OpenArena from
  120 to 130, Luanti from 119 to 131, SuperTuxKart stayed at 40. In Doom 3 that thread is now the slower one, and the game waits for
  it once in each picture, in `glGetError()`. The profiles below are from before.
- **A third picture on its way** since 29 December, while they follow each other within 12 ms: Doom 3 96 to 102 (four runs each). An OpenGL
  window had two, and its OpenGL thread waited for the GPU an eighth of the time. OpenArena stays at 143 and 144. `tests/glorder.m` finds no
  mixed picture and none that is older than the one before, at 360 to 890 pictures a second. Of what is left of that thread, 61 % is in
  `glDrawElements()`, most of it Apple's; 4 to 6 % asks WindowServer for each picture whether the window is opaque, and 6 % gives
  memory to the GPU.
- **WindowServer's part** is smaller since 26 December. It copied the picture of every window with the CPU, `malum_gpud` copied it
  again, and at the end of its own picture it waited for the GPU. Now the GPU reads the picture where the program drew it, and the
  display waits. Beside Doom 3 WindowServer takes 21 % of a core instead of 40 and `malum_gpud` 5 instead of 16, and 551 of 600
  refreshes of the display have a new picture instead of 407. The games have more pictures of their own on the screen for that, and
  most are 1 to 6 % faster. Luanti at first was not, with 119 to 123 instead of 126 to 131: `malum_gpud`
  waited for the game's picture before it answered WindowServer, and the game for an answer of WindowServer's
  (`SLSGetSurfaceOpacity`, 49 % of its OpenGL thread). Now WindowServer has its answer first, and the driver says that a picture
  is done before it does anything else: 139 to 143.
- An OpenGL window has two pictures on their way at most. More made no game faster, and the window server fell behind: it showed 3 of
  52 a second, some of them older than the one before. A program whose pictures take more than 40 ms waits for each.
- A dialog with macOS's glass that lies over a game costs it 5 % (Doom 3 88 instead of 93), as it is drawn anew for each picture.
- **OpenGL 2 renderer of OpenArena**: one core is busy with the game, Apple's OpenGL and this port's Metal driver, the
  GPU waits. Apple's OpenGL makes about 1200 command buffers of one picture (`malum-metal/programs/README.md`): it hands in all
  it has at each `glBufferSubData` into a buffer that is in use, which is 43 % of the main thread.
- **OpenGL 1 renderer of OpenArena**: 45 % of the main thread are the game itself, half of that its interpreter; Apple's OpenGL
  and this port's driver share the rest. A kernel per draw is gone, which wrote new indices because the driver had no quads and
  did not say that it can take a flat colour from the last corner: 94 pictures became 112 (`malum-metal/programs/README.md`).
- **The way to the display.** WindowServer drew the desktop in 16-bit floats, and the kernel turned each picture into 8 bits a colour. Since the
  night of 27 December it draws in 8 bits, and the display controller reads its pictures where they are. With a window that moves and changes
  60 times a second the kernel's part went from 2.8 ms for each picture to 0.17, which is 17 and 1 percent of a core, and 24 MB less go to and from
  memory. WindowServer needs 27 to 31 percent of a core as before (29 to 32), and `malum_gpud` 10 to 12 (10 to 13). At first that had 14 to 18:
  as a display that is not virtual gets more intermediate pictures, it made and destroyed several for each picture and waited for the GPU
  each time. It keeps them for the next picture now.
  The games are as fast as before (SuperTuxKart 58 and 81, Doom 3 92 to 95), as they had cores left.
- **Where the GPU's memory was wasted.** Apple's OpenGL asks for every use of every texture, a shader's writes among them, and Mesa's
  driver then laid its pixels out in rows and did not compress them. Since the evening of 27 December all of them are in tiles, and colour
  buffers are compressed (AFBC), also in RGBA16F. In turns with the driver before: The Witcher 2 18.6 for 15.7 pictures a second, SuperTuxKart with
  OpenGL 59 for 54, OpenArena's OpenGL 2 renderer 52.0 for 47.6. Doom 3 and OpenArena's OpenGL 1 renderer wait for the processor and are as
  before (four runs each: 138.4 and 137.2), as is Vulkan. The GPU gets 13 to 18 GB/s from memory (`RGBA16F`, noise, 1280x720), a core
  copies 14.7.
- **SuperTuxKart with OpenGL** had 42 pictures a second and has 55 since 27 December, 59 with the above. More than half of its main thread was
  `dynamic_cast`, with which the game looks at each object of the track for each picture. An earlier version of this page put that down to
  Apple's C++ library. It was this project's kernel: the library loads from C++ classes with `LDRAA`, which a Cortex-A76 does not
  have, and each one was emulated, 146,000 a second at 0.55 us and with all that the trip to the kernel throws out of the caches.
  Now the kernel puts the plain load in its place the first time. `dynamic_cast` is 3 % of the thread, and a fifth of its time it waits
  in `glGetError()` for the OpenGL thread, as Doom 3 does.
- **vkQuake** never had more than about 115 pictures a second, however little it drew, where Linux has 400 to 500. A window with three
  pictures got two of them back at each refresh of the screen, so 120 was the most for any program that draws with Metal. The driver
  now takes back what the window server has passed over (`malum-metal/programs/present.m`): a window that is only cleared went from
  120 to 4300 a second, vkQuake from 100 to 116, and from 113 to 260 without ambient occlusion. With vsync it stays at 60. A window
  with two pictures stays at 60, too, as one of them is on the screen; vkQuake asks for two.
- **vkQuake without ambient occlusion went from 308 to 342** on 29 December. The GPU was busy for 43 % of the time only. Three things, each left out in turn:
  - MoltenVK keeps 200 tables of arguments in one buffer, and the driver looked for the right one in a list, 1,400 times for each picture. It is a hash
    table now. Alone that is 308 to 322.
  - A program shows its picture when Metal says that its commands are scheduled. The driver said so when the GPU was done, so of the three pictures of a
    window the third came back late. It says so at once now, if the window has no vsync and its pictures take less than 12 ms, and the window server's
    drawing waits for the GPU. Without that: 313.
  - Six command buffers on their way instead of three, as vkQuake has three for each picture. Without that: 324.
  - Tried, and no gain: the GPU reading the arguments of indirect draws itself, no lock at the end of a command buffer, shorter naps.
  - If a picture that was shown early takes more than 40 ms, the window is drawn once more when it is done, and for ten seconds the program is told late
    again. The window server waits 50 ms at most, so for a moment such a picture can be seen half drawn.
- **Total War: ATTILA**, whose benchmark is not in the table as there is no version for Linux on ARM: 20.4 pictures a second at 1280x720 with all
  settings at their lowest, 3.1 at 1920x1080 with nearly all at their highest, where the GPU needs more than 200 ms for each. At the lowest
  the driver's thread was busy all the time and half of that with buffers that it gave back and made again. A shader with more numbers
  than registers has a stack for each thread of the GPU, 76 MB together, and each of 50 batches in a picture had its own. They
  share one now (`malum-metal/drm-mali/mesa-patches/0018-one-buffer-of-stacks.patch`), and it is 20 instead of about 14.
- With four samples it has 45. Multisampling alone costs 6 %; together with ambient occlusion and sorted transparency, which break up
  the pass, all samples go to memory and back several times.
- **SuperTuxKart with Vulkan** waits for its pictures. Its main thread needs 7.6 ms of processor time for each in macOS and 6.95
  in Linux, over the whole race, and is busy for 56 and 73 % of the time. In macOS it waits for the GPU to be done with earlier
  work (17 % of the time in a sampled run) and for `CAMetalLayer` to have a drawable again (14 %). In Linux the GPU is the limit,
  too: with 400 and 600 MHz the game has 47 and 69 pictures a second, which is about 8.5 million cycles for each. In macOS a picture
  takes 13.3 ms at 1000 MHz, so more has to be done for it there, or the GPU has gaps. Which of these is not known yet.
  (An earlier version of this page said that the game's own code takes 9 ms instead of 6. That came from a sample of a few seconds.)
- **Instructions that the processor does not have.** Boot with `malum_trapstat=1` and look for `malum:trap` in the kernel's log. Beside
  Doom 3 there were 27,000 a second: `LDRAA` in Apple's libraries (above), and `LDAPUR` and `STLUR` in this port's own driver, since a compiler
  for macOS takes the processor for an M1. All of it is built for the Cortex-A76 now. 140 a second are left. Only SuperTuxKart got
  faster by more than 2 %. Programs made for Apple silicon bring their own: Steam's Chromium runs up to 800,000 `LDAPUR` and `STLUR` a second while it
  starts, and The Long Dark 47,000 `EOR3`. Those are emulated in the exception vector now, in 125 and 92 ns instead of about 600. Steam's window is
  there after 9 to 10 s, before after 15 to 24.
- **Programs with more threads than fast cores** get the four A55 for certain since 28 December, whatever their priority: eight threads that
  calculate take 2.0 to 2.2 s, and took 2.4 to 3.6. Four threads or less, and games, stay on the A76 as before
- **JavaScript that calculates** is 4 to 9 times as fast in Safari since 28 December: a bilinear picture of 960x600 takes 24 ms instead of 88, a terrain from noise
  25 instead of 181, a chart of 200,000 values 6 instead of 57. `Math.floor()`, `Math.round()` and an index with a fraction took 120 ns each, for
  `FRINT32Z`, and take 2.5 to 4 now ([README](../../malum-xlate/README.md)). Web pages with little of that are as before: Speedometer 3.1 7.66 and 7.52, before
  7.72 and 7.66.
- **The system does not make code slower**, but for such instructions. A program that walks a tree of objects as a scene graph does, from the same source and
  compiler, takes the same time on both: 4375 objects 49 ns each in macOS and 58 in Linux; 15,818 objects 59 and 100, or 59 and 58
  from one block of memory. Beside SuperTuxKart the last pair becomes 94 and 78, as WindowServer and `malum_gpud` use the 3 MB of L3
  cache more than Weston does. Others take 0.1 % of a thread's time in macOS while the game runs. Large pages are not the
  reason either: Linux without them has 136 instead of 139 in Doom 3.
- **Doom 3** was the game that waited for this port's driver, at 61 pictures a second. The driver lets a queue have only so much
  work on its way, and one picture of Doom 3 was more than that: the GPU ran out of work, 21 % of the main thread waited, and
  twice as much for OpenGL's queues made it 75. Views of textures and small buffers no longer wait for the command buffer
  before to be committed, which with some smaller things made it 81. Now it is Apple's OpenGL for a third, the game for a
  quarter, and the driver for less than that.
- **Waiting for the picture** is what OpenGL programs no longer do. AppKit hands the surface of an OpenGL window to the window
  server at once, so `-commit` had to return only when the GPU was done with it: half of the time of Luanti's main thread. Now
  the window server's drawing waits instead (`malum-metal/programs/README.md`). On one system, with nothing else changed:
  OpenArena's OpenGL 1 renderer 66.8 and 99.6, SuperTuxKart with OpenGL 24.4 and 36.0.
