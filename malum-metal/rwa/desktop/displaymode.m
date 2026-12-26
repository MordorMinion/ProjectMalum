/* displaymode [N [keep]]: list the modes of the main display, or switch to number N, until logout or for good.
 *
 * macOS hides the double density modes of a monitor below 4K: neither the Displays settings nor CGDisplayCopyAllDisplayModes()
 * have them. WindowServer takes them all the same: 1280x720 drawn with 2560x1440 pixels, and shrunk by the display controller
 * (malum-kext/vop_scale.hpp), is sharper than either size alone on a 1920x1080 monitor. Run it in the session of the user:
 *
 *   clang -o displaymode displaymode.m -framework CoreGraphics
 *
 * SPDX-License-Identifier: MIT */
#import <CoreGraphics/CoreGraphics.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DESCRIPTION = 0xd4 }; /* bytes: number, flags, width, height, ..., and the density at the end */

int main(int argc, char **argv) {
    CGError (*configure)(CGDisplayConfigRef, CGDirectDisplayID, int) =
        dlsym(RTLD_DEFAULT, "CGSConfigureDisplayMode");
    CGError (*current)(CGDirectDisplayID, int *) = dlsym(RTLD_DEFAULT, "CGSGetCurrentDisplayMode");
    CGError (*count)(CGDirectDisplayID, int *) = dlsym(RTLD_DEFAULT, "CGSGetNumberOfDisplayModes");
    CGError (*describe)(CGDirectDisplayID, int, void *, int) =
        dlsym(RTLD_DEFAULT, "CGSGetDisplayModeDescriptionOfLength");
    const CGDirectDisplayID display = CGMainDisplayID();
    int now = -1, modes = 0;
    if (!configure || !current || !count || !describe || current(display, &now) || count(display, &modes)) {
        fprintf(stderr, "no display, or this macOS has no such functions\n");
        return 1;
    }
    if (argc > 1) {
        const int wanted = atoi(argv[1]);
        const int keep = argc > 2 && !strcmp(argv[2], "keep");
        CGDisplayConfigRef change;
        if (wanted < 0 || wanted >= modes || CGBeginDisplayConfiguration(&change)) return 1;
        if (configure(change, display, wanted) ||
            CGCompleteDisplayConfiguration(change, keep ? kCGConfigurePermanently : kCGConfigureForSession)) {
            fprintf(stderr, "macOS does not take this mode\n");
            return 1;
        }
        current(display, &now);
        printf("mode %d\n", now);
        return now != wanted;
    }
    for (int i = 0; i < modes; i++) {
        uint32_t mode[DESCRIPTION / 4] = {0};
        float density;
        if (describe(display, i, mode, sizeof mode)) continue;
        memcpy(&density, &mode[DESCRIPTION / 4 - 1], sizeof density);
        if (mode[1] & 0x40000000u) continue; /* cannot be used */
        printf("%c %2d  %ux%u%s%s\n", i == now ? '*' : ' ', i, mode[2], mode[3], density > 1 ? " HiDPI" : "",
               mode[1] & 0x00200000u ? ", hidden" : "");
    }
    return 0;
}
