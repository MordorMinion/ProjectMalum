#!/bin/sh
# Build malum_usb2d on a Mac with the Command Line Tools: build.sh [OUTPUT]. With PRETEND=1 it has devices that do not exist, for
# a test of everything above the hardware (tests/pretend.c).
set -eu
cd "$(dirname "$0")"
sources="hcd.c ehci.c ohci.c port.c"
more=
[ "${PRETEND:-0}" = 1 ] && sources=tests/pretend.c && more=-DUSB2_PRETEND
# shellcheck disable=SC2086
exec clang -std=gnu11 -fobjc-arc -O2 -Wall -Wextra -Wno-unused-parameter -Werror -I../malum-kext -I. $more \
    -framework Foundation -framework IOKit -framework IOUSBHost -o "${1:-malum_usb2d}" malum_usb2d.m $sources
