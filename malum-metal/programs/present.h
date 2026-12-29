/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>

/* From now on windows with vsync off get their pictures back as soon as there is a newer one (present.m). Only once, and not at
 * all where CoreAnimation is not as expected. */
void malum_present_at_once(void);
/* Has this program shown a picture without vsync in the last tenth of a second? */
bool malum_presents_unsynced(void);
/* The GPU begins to write to a window's picture that may be shown before it is done, and is done with it. If it was shown and took
 * so long that the window server has not waited (malum_gpud.c), the window is drawn once more. */
void malum_picture_begins(unsigned surface);
void malum_picture_done(unsigned surface);
/* The same for an OpenGL window. The first once per program, before its first picture; the second in place of malum_picture_begins(),
 * while AppKit shows the picture. */
void malum_watch_opengl(void);
void malum_opengl_picture_begins(unsigned surface);
