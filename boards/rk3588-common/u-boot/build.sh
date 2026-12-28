#!/bin/bash
# The U-Boot that starts macOS on an RK3588 board: v2026.10 with the patches of this directory.
#
#   ./build.sh U_BOOT_SOURCE OUT [BOARD]      # a clean checkout of v2026.10; it is changed
#
# BOARD is orangepi-5-plus (the default) or rock-5b-plus, which nobody has tried yet.
#
# OUT/malum-uboot2.img goes on the SD card, where an unchanged U-Boot starts it with booti (docs/rk3588/HOWTO.md). It sets the
# clocks and voltages, draws the first picture and loads the kernel image from the SSD.
# OUT/BOOTAA64.EFI starts it from the SSD on a board with a UEFI in its SPI flash (efi_start.c, efi_start.sh).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=${1:?U-Boot source} OUT=${2:?output directory} BOARD=${3:-orangepi-5-plus}
case $BOARD in
orangepi-5-plus) DEFCONFIG=orangepi-5-plus-rk3588_defconfig ;;
rock-5b-plus) DEFCONFIG=rock5b-rk3588_defconfig ;;
*) echo "unknown board $BOARD" >&2; exit 1 ;;
esac
export CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}
mkdir -p "$OUT" && OUT=$(cd "$OUT" && pwd)
cd "$SRC"
[ "$(make -s ubootversion)" = 2026.10 ] || { echo "$SRC is not U-Boot v2026.10" >&2; exit 1; }
for name in hdmi cpu-clock fast-start usb; do
    patch -s -p1 < "$HERE/v2026.10-rk3588-$name.patch"
done
make -s "$DEFCONFIG"
scripts/kconfig/merge_config.sh -m .config "$HERE/$BOARD.config" > /dev/null
make -s olddefconfig
while read -r line; do
    case $line in CONFIG_*) grep -qxF "$line" .config || { echo "not set: $line" >&2; exit 1; } ;; esac
done < "$HERE/$BOARD.config"
make -s -j"$(nproc)" u-boot.bin
cp u-boot.bin "$HERE/image.S" "$OUT/"
cd "$OUT"
"${CROSS_COMPILE}gcc" -c image.S -o image.o
"${CROSS_COMPILE}ld" -Ttext=0 -e 0 image.o -o image.elf
"${CROSS_COMPILE}objcopy" -O binary image.elf malum-uboot2.img
rm image.S image.o image.elf u-boot.bin
"$HERE/efi_start.sh" "$OUT"
ls -l malum-uboot2.img BOOTAA64.EFI
