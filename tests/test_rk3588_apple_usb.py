#!/usr/bin/env python3
"""Apple's USB stack on the RK3588: device tree, kernelcache patches and the map of the memory below 4 GiB."""
from __future__ import annotations

import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(REPO_ROOT / "malum-kext"), str(REPO_ROOT / "boards" / "rk3588-common")]
import apple_usb  # noqa: E402
import apple_usb_dt as dt  # noqa: E402
import apple_usb_patches as patches  # noqa: E402

ARGS = "-v malum_usb=apple malum_usb_dma=0x52000000 malum_xhci_bar=0xfc400000"


def tree() -> dt.Node:
    gic = dt.Node([dt.prop("name", b"gic\0"), dt.prop("AAPL,phandle", dt.u32s(7)), dt.prop("reg", dt.u64s(*range(6)))])
    arm_io = dt.Node([dt.prop("name", b"arm-io\0"), dt.prop("ranges", dt.u64s(0, 0xF000_0000, 0x1000_0000))], [gic])
    return dt.Node([dt.prop("name", b"device-tree\0")], [arm_io])


class TestDeviceTree(unittest.TestCase):
    def test_controllers(self) -> None:
        self.assertEqual(apple_usb.controllers(ARGS), (0xFC40_0000, 0))
        self.assertEqual(apple_usb.controllers(ARGS + " malum_xhci_bar2=0xfc000000"), (0xFC40_0000, 0xFC00_0000))
        for wrong in ("malum_usb=apple malum_usb_dma=0x52000000", ARGS.replace("=apple", "=x"), "malum_xhci_bar=0xfc400000",
                      ARGS.replace("0x52000000", "0x52000800"), ARGS.replace("0x52000000", "0xfd000000")):
            with self.assertRaises(apple_usb.LayoutError, msg=wrong):
                apple_usb.controllers(wrong)

    def test_nodes(self) -> None:
        blob = dt.serialize(tree()) + b"tail"
        out = apple_usb.add_nodes(blob, 0x1_0300_0000, (0xFC40_0000, 0xFC00_0000))
        self.assertTrue(out.endswith(b"tail"))
        arm_io = dt.parse(out)[0].child("arm-io")
        pcie, gic = arm_io.child("pcie"), arm_io.child("gic")
        # The frame is the GIC's new, fourth range, reached through the alias of RAM.
        self.assertEqual(gic.get("reg").value[48:], dt.u64s(dt.RAM_ALIAS + 0x1_0300_0000, dt.FRAME_SIZE))
        self.assertEqual(pcie.get("msi-frame-index").value, dt.u32s(3))
        self.assertEqual(pcie.get("AAPL,phandle").value, dt.u32s(8))
        self.assertEqual(pcie.get("device-interrupt-parent").value, dt.u32s(7))
        # PCI address of each BAR -> arm-io -> the controller
        # an entry each, as the bridge translates only the beginning of one
        entries = list(struct.iter_unpack("<IQQQ", pcie.get("ranges").value))
        child = entries[0][2]
        self.assertEqual(entries, [(0x0200_0000, dt.PCI_WINDOW + i * apple_usb.BAR_SIZE, child + i * apple_usb.BAR_SIZE,
                                    apple_usb.BAR_SIZE) for i in range(2)])
        ranges = list(struct.iter_unpack("<QQQ", arm_io.get("ranges").value))
        self.assertEqual(ranges[2:], [(child, 0xFC40_0000, apple_usb.BAR_SIZE),
                                      (child + apple_usb.BAR_SIZE, 0xFC00_0000, apple_usb.BAR_SIZE)])

    def test_refusals(self) -> None:
        once = apple_usb.add_nodes(dt.serialize(tree()), 0x1000, (0xFC40_0000, 0))
        with self.assertRaises(apple_usb.LayoutError):
            apple_usb.add_nodes(once, 0x1000, (0xFC40_0000, 0))
        taken = tree()
        taken.child("arm-io").get("ranges").value += dt.u64s(dt.RAM_ALIAS, 0, 0x1000)
        with self.assertRaises(apple_usb.LayoutError):
            apple_usb.add_nodes(dt.serialize(taken), 0x1000, (0xFC40_0000, 0))


class TestPatches(unittest.TestCase):
    def test_got_forms(self) -> None:
        old, new = patches.VIRT_BASE + 0x374_C50C, patches.VIRT_BASE + 0x1D8_8820
        self.assertEqual(patches.got_target(old), old)
        self.assertEqual(patches.got_word(old, new), new)
        chained = 0x8011_0000_0374_C50C  # as in the kernelcache: signed, next fixup 2 words on
        self.assertEqual(patches.got_target(chained), old)
        self.assertEqual(patches.got_word(chained, new), 0x8011_0000_01D8_8820)
        with self.assertRaises(ValueError):
            patches.got_word(chained, patches.VIRT_BASE + (1 << 30))

    def test_transfers_report_to_interrupter_0(self) -> None:
        """The words that go in have an interrupter target in bits 31:22, those that come out have none."""
        for patch in patches.RK3588.words:
            if "prepare" not in patch.function:
                continue
            old, new = patch.old[0], patch.new[0]
            self.assertEqual(old & 31, new & 31)  # the same register
            if old >> 23 == 0x52A00000 >> 23:  # movz wN, #x, lsl #16
                self.assertIn((old >> 5 & 0xFFFF) << 16, (1 << 22, 2 << 22))
                self.assertEqual(new, 0x52800000 | old & 31)
            else:  # orr wD, wN, #x -> mov wD, wN
                self.assertEqual(new, 0x2A0003E0 | (old >> 5 & 31) << 16 | old & 31)

    def test_start_goes_on_with_one_interrupter(self) -> None:
        patch = next(p for p in patches.RK3588.words if p.function == patches.XHCI_START)
        self.assertEqual(patch.old[:2], patch.new[:2])
        offset = (patch.old[2] >> 5 & 0x7FFFF) * 4  # b.hi
        self.assertEqual(patches.b_target(0, patch.new[2]), offset)


class TestPageMap(unittest.TestCase):
    def test_against_a_list(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if cxx is None:
            self.skipTest("no C++ compiler (clang++ or g++)")
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / "page_map")
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(REPO_ROOT / "malum-kext"),
                            str(REPO_ROOT / "tests" / "page_map_driver.cpp"), "-o", exe], check=True)
            done = subprocess.run([exe], capture_output=True, text=True, check=False)
            self.assertEqual((done.returncode, done.stdout), (0, ""))


if __name__ == "__main__":
    unittest.main()
