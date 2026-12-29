#!/bin/bash
# The kernel image for a Radxa ROCK 5B+ with 8 GB. Made from the board's device tree and what the Orange Pi 5 Plus has shown:
# NOBODY HAS TRIED IT YET. docs/rk3588/rock-5b-plus.md has the steps before it, and what to measure for the lines marked "?".
#
#   rock_5b_plus.sh OUT.img [options of pack_rk3588.py, e.g. $(cat WORK/trust.args) or --boot-uuid ...]
#
# RAM_GB=16 for a board with more. NVME_BAR: where U-Boot puts BAR0 of the drive ("pci bar" at its prompt); the board has two slots, at
# controllers of their own. EXTRA_ARGS and WATCHDOG as in orangepi_5_plus.sh.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:?output file}
shift
KERNEL=build/work/vma2_rk3588.img KEXT=build/work/kext-rk3588
python3 malum-kext/build_malum_kext.py --nvme-only --apple-usb --kc-out "$KERNEL" --build-dir "$KEXT"
# The same chip, so the same addresses as on the Orange Pi, but for these. The two USB 3 ports have a controller each (0xfc400000 and
# 0xfcd00000), so the one of the USB-C port waits. No malum_jack and malum_mic: the sound chip is another one (ES8316).
# No malum_mali_mhz: the GPU keeps the clock that belongs to 800 mV.
ARGS=(
    fips_mode=4
    "malum_nvme_bar=${NVME_BAR:-0xf0300000}" # ?
    malum_eth_bar=0xf4300000 # ?
    malum_xhci_bar=0xfc400000 malum_xhci_bar2=0xfcd00000 malum_usb_dma=0x52000000
    malum_usb2_dma=0x56000000 AppleUSBUserHCI-isoch=1
    malum_vop=0xfdd90000 malum_vop_fb=0x65000000 malum_cpu_gfx=1
    malum_mali_mem=0x61000000
    malum_vdec=1 malum_av1_tables=0x56800000 malum_sd=1
    malum_hdmi_audio=1 malum_audio_dma=0x50400000
    malum_fan_pwm=0xfd8b0010
    malum_watchdog=1
    malum_rtc=1 "malum_epoch=$(printf '0x%08x' "$(date +%s)")"
)
RAM_GB=${RAM_GB:-8}
case $RAM_GB in # what the GPU may borrow of macOS's memory when its own 3.1 GB are used up
8) BORROW=0x40000000 ;;
*) BORROW=0x180000000 ;;
esac
TRUST=()
for tool in build/work/apfs_grow build/work/apfs_grow_xart; do # of bringup/nvme-image/build_image.py
    [ ! -f "$tool" ] || TRUST+=(--trust-tool "$tool")
done
RAMLOG=(--ramlog --heartbeat 0 --no-monitor --wdt-deadline "${WATCHDOG:-0}")
python3 boards/rk3588-common/pack_rk3588.py --board rock-5b-plus --ram-gb "$RAM_GB" --kernel "$KERNEL" \
    --apple-usb "$KEXT/apple_usb.json" --a76 --a55 4 --high-memory --gpu-memory 0xc6000000 --gpu-borrow "$BORROW" \
    --system-root build/macos27-rootfs "${RAMLOG[@]}" "${TRUST[@]}" --extra-args "${ARGS[*]} ${EXTRA_ARGS:-}" --out "$OUT" "$@"
