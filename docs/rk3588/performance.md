# macOS and Linux on the same Orange Pi 5 Plus

![fastfetch in macOS's Terminal: macOS 27.2.1, host Orange Pi 5 Plus, GPU Arm Mali-G610](images/fastfetch-macos.webp)

![fastfetch in a terminal of Weston: Debian, Linux 7.3.11, the same board](images/fastfetch-linux.webp)

Pictures per second, 25 December 2026, macOS with OpenGL again on the 26th, the same 16 GB board with a heatsink and a fan, below 50 °C on Linux:

| Game | Window | Linux | macOS | macOS / Linux |
|---|---|---|---|---|
| OpenArena, recorded match, OpenGL 1 renderer | 1280x720 | 173.0 | 111 to 113 | 65 % |
| OpenArena, recorded match, OpenGL 2 renderer | 1280x720 | 60.2 | 44.0 | 73 % |
| SuperTuxKart 1.5, its benchmark, Vulkan | 1280x720 | 87.9 | 61.5 | 70 % |
| SuperTuxKart 1.5, its benchmark, OpenGL | 1280x720 | 78.5 | 37.0 | 47 % |
| Luanti, standing at the start of one world, view range 200 | 1024x600 | 205 | 104 | 51 % |

The display shows 60 pictures a second. That is no limit for a program with vsync off, as the first row says; Linux drew the
faster ones without showing each.

What was the same: the size of the window, the settings files (compared after the runs: no difference in the 379 variables of
OpenArena and the 47 video settings of SuperTuxKart), vsync off, no sound in OpenArena. The big cores run at 2.15 to 2.18 GHz on
both, measured with a loop of additions; Linux calls it 2.4.

What was not:

- The GPU runs at 750 MHz in macOS and at 786 MHz in Linux.
- Linux had all eight cores, macOS the four Cortex-A76 and three Cortex-A55, which only help when those have no time left.
- Linux is Debian sid of that day: Linux 7.3.11, Mesa 26.3.3, Weston 16.0.2, with the games in memory. macOS is 27.2.1 (26B131)
  with this port's driver on Mesa dba445e, and has its whole desktop beside the game.
- Luanti is 5.18.1 in macOS and 5.15.2 in Debian. OpenArena's engine is ioquake3 2d3151f, compiled on the board, and Debian's
  snapshot of 19 July 2026.
- One run for each number of Linux, three for macOS with the first renderer of OpenArena and one with the others, but for
  SuperTuxKart with Vulkan (two).

## Where the time goes in macOS

- **OpenGL 2 renderer of OpenArena**: one core is busy with the game, Apple's OpenGL and this port's Metal driver, the
  GPU waits. Apple's OpenGL makes about 1200 command buffers of one picture (`malum-metal/programs/README.md`): it hands in all
  it has at each `glBufferSubData` into a buffer that is in use, which is 43 % of the main thread.
- **OpenGL 1 renderer of OpenArena**: 45 % of the main thread are the game itself, half of that its interpreter; Apple's OpenGL
  and this port's driver share the rest. A kernel per draw is gone, which wrote new indices because the driver had no quads and
  did not say that it can take a flat colour from the last corner: 94 pictures became 112 (`malum-metal/programs/README.md`).
- **SuperTuxKart with OpenGL**: more than half of the time of its main thread is `dynamic_cast`, with which the game looks at each
  object of the track for each picture: about 25 ms of it. In Linux a whole picture takes 13, so GCC's C++ library must be much
  quicker at that than Apple's. The driver is idle nine tenths of the time. The game's Vulkan renderer does not do that.
- **SuperTuxKart with Vulkan** draws as fast as the display on average, with moments of about 33.
- **Waiting for the picture** is what OpenGL programs no longer do. AppKit hands the surface of an OpenGL window to the window
  server at once, so `-commit` had to return only when the GPU was done with it: half of the time of Luanti's main thread. Now
  the window server's drawing waits instead (`malum-metal/programs/README.md`). On one system, with nothing else changed:
  OpenArena's OpenGL 1 renderer 66.8 and 99.6, SuperTuxKart with OpenGL 24.4 and 36.0.
