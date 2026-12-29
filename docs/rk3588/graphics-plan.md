# One graphics driver: kuudori's, with what this port has learned

The owner's wish of 29 December 2026: bring kuudori's graphics driver to the level of this port's or above it, for games and for the desktop. The two are compared in [mali-comparison.md](mali-comparison.md).

**What "level" means:** the game table in the [README](../../README.md#games-compared-with-linux), the desktop at rest and at work, the programs in the README, and the 58 driver tests in
`malum-metal/programs/tests/`. A step counts when these are as good as with this port's driver, measured on the same board on the same day.

## What there is on 29 December

| Part | Where |
|---|---|
| The GPU's kernel driver | [#119](https://github.com/Cam396/ProjectMalum/pull/119) to [#122](https://github.com/Cam396/ProjectMalum/pull/122), in review. 99 MHz, and without the calls for showing a picture |
| HDMI | [#118](https://github.com/Cam396/ProjectMalum/pull/118), in review, for the Orange Pi 5 |
| Metal, Mesa, the shader compiler | [#107](https://github.com/Cam396/ProjectMalum/pull/107), a draft. Its two patches still fit today's `main` |
| Which of our changes to Mesa it needs | The [table in the comparison](mali-comparison.md#mesa-patch-by-patch) |

## Steps

1. **Run it here.** In this port's kernel, beside its own driver, one or the other by a boot argument. That kernel has the rest that a desktop needs, which `main` has not yet on the Orange Pi 5 Plus: writing to the
   SSD, all cores, USB. The calls for showing a picture have to be connected with this port's display. Mesa and the bundle have to be built on Linux; kuudori's scripts want a Mac
2. **The tests.** All 58, and note which fail and why. Then WindowServer
3. **Mesa:** 0015, 0010, 0016, 0018, 0014, 0008, one at a time, each with its test. Then the ones for speed: 0017, 0012 with 0011, 0004, 0006
4. **Programs.** What this port's driver for programs has and `MalumV3DMetal.m` has not: argument buffers with thousands of textures, several samples, combined depth and stencil, first instances, indirect draws whose
   numbers the GPU writes, OpenGL's needs, late pictures
5. **Speed.** The clock (1000 MHz here), then profiles of each game against this port's driver
6. **To the main project,** each as a small pull request of its own with its test, after kuudori's parts are in

What comes from GPL drivers here (the GPU's supply and clock, `mali_supply_rk3588.cpp`) stays here. Mesa's patches, the tests and the findings are MIT.
