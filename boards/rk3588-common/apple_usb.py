"""Device tree of an RK3588 image whose USB 3 controllers belong to Apple's USB stack (docs/APPLE-USB-STACK.md).

As malum-kext/apple_usb_dt.py does for the Pi 5: /arm-io/pcie makes Apple's virtual PCIe bridge start, whose two functions
are the controllers of the boot-args malum_xhci_bar and malum_xhci_bar2. Their BARs lie beside each other in PCI space; the
controllers do not, so each has its own entry in /arm-io's ranges.
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "malum-kext"))
import apple_usb_dt as dt  # noqa: E402

BAR_SIZE = 0x10_0000  # apple_usb_bridge.hpp: kBarSize
BAR_ALIAS = dt.RAM_ALIAS + dt.RAM_ALIAS_SIZE  # arm-io address of the first BAR
DMA_SIZE = 64 << 20  # apple_usb_rk3588.cpp
BAR_ARGS = ("malum_xhci_bar", "malum_xhci_bar2")


class LayoutError(ValueError):
    pass


def controllers(boot_args: str) -> tuple[int, ...]:
    """The controllers' physical addresses; 0 for one that is not there."""
    words = dict(w.split("=", 1) for w in boot_args.split() if "=" in w)
    found = tuple(int(words.get(name, "0"), 0) for name in BAR_ARGS)
    if not any(found):
        raise LayoutError(f"Apple's USB stack needs a controller: {' or '.join(BAR_ARGS)}")
    dma = int(words.get("malum_usb_dma", "0"), 0)
    if dma == 0 or dma % (1 << 20) or dma + DMA_SIZE > 1 << 32:
        raise LayoutError(f"Apple's USB stack needs malum_usb_dma, {DMA_SIZE >> 20} MiB below 4 GiB")
    if words.get("malum_usb") != "apple":
        raise LayoutError("Apple's USB stack needs malum_usb=apple")
    return found


def add_nodes(blob: bytes, frame_pa: int, phys: tuple[int, ...]) -> bytes:
    """frame_pa: the MSI frame in the kext, which Apple's bridge wants to see among the GIC's registers."""
    root, end = dt.parse(blob)
    arm_io = root.child("arm-io")
    gic = arm_io.child("gic") if arm_io else None
    if not arm_io or not gic or arm_io.child("pcie"):
        raise LayoutError("/arm-io without gic, or already with pcie")
    ranges, reg, phandle = arm_io.get("ranges"), gic.get("reg"), gic.get("AAPL,phandle")
    if ranges is None or len(ranges.value) % 24 or reg is None or len(reg.value) % 16 or phandle is None:
        raise LayoutError("unexpected /arm-io ranges or gic registers")
    new = [(dt.RAM_ALIAS, 0, dt.RAM_ALIAS_SIZE)]
    new += [(BAR_ALIAS + i * BAR_SIZE, pa, BAR_SIZE) for i, pa in enumerate(phys) if pa]
    for at in range(0, len(ranges.value), 24):
        child, _, size = struct.unpack_from("<QQQ", ranges.value, at)
        if any(child < c + s and c < child + size for c, _, s in new):
            raise LayoutError("/arm-io ranges already cover the new addresses")
    ranges.value += b"".join(dt.u64s(*r) for r in new)
    frame = dt.RAM_ALIAS + frame_pa
    index = len(reg.value) // 16
    reg.value += dt.u64s(frame, dt.FRAME_SIZE)
    arm_io.children.append(dt.Node(props=[
        dt.prop("name", b"pcie\0"),
        dt.prop("compatible", b"pcie,vmapple1\0"),
        dt.prop("device_type", b"pci\0"),
        dt.prop("AAPL,phandle", dt.u32s(max(dt.phandles(root)) + 1)),
        dt.prop("#address-cells", dt.u32s(3)),
        dt.prop("#size-cells", dt.u32s(2)),
        dt.prop("reg", dt.u64s(frame, dt.FRAME_SIZE)),  # ECAM, never read: the config accessors go to the kext
        # An entry for each BAR: the bridge translates only the beginning of one, and what follows would be behind the first
        # controller, where that appears once more.
        dt.prop("ranges", b"".join(dt.u32s(0x02000000) + dt.u64s(dt.PCI_WINDOW + i * BAR_SIZE, BAR_ALIAS + i * BAR_SIZE, BAR_SIZE)
                                   for i in range(len(phys)))),
        dt.prop("bus-range", dt.u32s(0, 8)),
        dt.prop("dev-range", dt.u32s(0, 0xFF)),
        dt.prop("interrupt-base", dt.u32s(0x40)),  # unused: resolvePCIInterrupt goes to the kext
        dt.prop("msi-frame-index", dt.u32s(index)),
        dt.prop("device-interrupt-parent", phandle.value),
    ]))
    return dt.serialize(root) + blob[end:]
