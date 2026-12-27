#!/bin/bash
# The kernel image for an Orange Pi 5 Plus with 16 GB and everything that works on it (docs/rk3588/HOWTO.md):
#
#   orangepi_5_plus.sh OUT.img [options of pack_rk3588.py, e.g. $(cat WORK/trust.args) or --boot-uuid ...]
#
# Needs build/work/vma2_arm64_e.img (malum-xlate/README.md, "Preparing the kernelcache"). EXTRA_ARGS adds boot-args. With
# WATCHDOG=SECONDS the board resets itself after that time, for trying a kernel on a board that nobody is at.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:?output file}
shift
KERNEL=build/work/vma2_rk3588.img KEXT=build/work/kext-rk3588
python3 malum-kext/build_malum_kext.py --nvme-only --apple-usb --kc-out "$KERNEL" --build-dir "$KEXT"
# Addresses: BAR0 of the NVMe drive and BAR2 of the two network controllers as U-Boot assigns them, the USB 3 and display
# controllers, and memory below 4 GiB that macOS does not have. malum-kext/README.md explains each argument.
ARGS=(
    fips_mode=4 # skips the self-test of Apple's crypto library, so that the kernel may translate its code (malum-xlate/README.md)
    malum_nvme_bar=0xf0300000 malum_eth_bar=0xf4300000 malum_eth_bar2=0xf3300000
    malum_xhci_bar=0xfc400000 malum_xhci_bar2=0xfc000000 malum_usbc=1 malum_usb_dma=0x52000000
    malum_usb2_dma=0x56000000 AppleUSBUserHCI-isoch=1
    malum_vop=0xfdd90000 malum_vop_fb=0x65000000 malum_cpu_gfx=1
    malum_mali_mem=0x61000000 malum_mali_mhz=1000
    malum_vdec=1
    malum_hdmi_audio=1 malum_jack=1 malum_mic=1 malum_audio_dma=0x50400000
    malum_fan_pwm=0xfd8b0030
    malum_rtc=1 "malum_epoch=$(printf '0x%08x' "$(date +%s)")" # the date for a clock chip that was without power
)
TRUST=()
for tool in build/work/apfs_grow build/work/apfs_grow_xart; do # of bringup/nvme-image/build_image.py
    [ ! -f "$tool" ] || TRUST+=(--trust-tool "$tool")
done
RAMLOG=(--ramlog --heartbeat 0)
if [ -n "${WATCHDOG:-}" ]; then
    RAMLOG+=(--wdt-deadline "$WATCHDOG")
else
    RAMLOG+=(--wdt-deadline 0 --no-monitor)
fi
python3 boards/rk3588-common/pack_rk3588.py --kernel "$KERNEL" --apple-usb "$KEXT/apple_usb.json" --a76 --a55 3 \
    --high-memory --gpu-memory 0xc6000000 --gpu-borrow 0x180000000 --system-root build/macos27-rootfs "${RAMLOG[@]}" "${TRUST[@]}" \
    --extra-args "${ARGS[*]} ${EXTRA_ARGS:-}" --out "$OUT" "$@"
