#!/usr/bin/env python3
"""boards/rk3588-common/rk3588_boot_data.py: layout rules, and the device tree and boot_args it builds from
the stock 26B131 DeviceTree.vma2macosap.bin (skipped when that Apple input is absent)."""
from __future__ import annotations

import re
import struct
import sys
import unittest
import uuid
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import rk3588_boot_data as rk  # noqa: E402
from appledt import DeviceTree  # noqa: E402  (path added by rk3588_boot_data)
from malum_pack import KC_PA  # noqa: E402

RD_LEN = 358 * 1024 * 1024
TC_LEN = 0x5AB0


class Layout(unittest.TestCase):
    def test_default_fits_low_bank_with_ramdisk(self):
        rk.check_layout(rk.MEM_SIZE, RD_LEN, [])
        self.assertLessEqual(rk.PHYS_BASE + rk.MEM_SIZE, rk.DRAM_LOW_END)

    def test_malum_pi_default_runs_into_mmio(self):
        with self.assertRaisesRegex(rk.LayoutError, "past the DRAM bank end"):
            rk.check_layout(0xBC000000, 0, [])

    def test_high_memory(self):
        rk.check_layout(rk.HIGH_MEM_SIZE, RD_LEN, [], rk.HIGH_SHIFT)
        self.assertGreaterEqual(rk.MALUM_LOW + rk.HIGH_SHIFT, 0xF000_0000)
        for size, shift in ((rk.HIGH_MEM_SIZE + 0x200_0000, rk.HIGH_SHIFT), (rk.HIGH_MEM_SIZE, 0), (rk.MEM_SIZE, 0x4000)):
            with self.subTest(size=size, shift=shift), self.assertRaises(rk.LayoutError):
                rk.check_layout(size, 0, [], shift)

    def test_high_memory_of_each_board(self):
        """16 GB: the values that the Orange Pi 5 Plus runs with. 8 GB: all in the bank from 4 to 8 GiB."""
        self.assertEqual((rk.high_mem_size(16), rk.HIGH_MEM_SIZE, rk.HIGH_END), (0x2_F800_0000, 0x2_F800_0000, 0x3_FC00_0000))
        self.assertEqual(rk.high_mem_size(8), 0xFC00_0000)
        rk.check_layout(rk.high_mem_size(8), RD_LEN, [], rk.HIGH_SHIFT, rk.HIGH_ENDS[8])
        # the panic log has to fit behind it
        top = rk.HIGH_ENDS[8] - rk.PHYS_BASE - rk.HIGH_SHIFT - rk.PANIC_SIZE
        rk.check_layout(top, RD_LEN, [], rk.HIGH_SHIFT, rk.HIGH_ENDS[8])
        with self.assertRaises(rk.LayoutError):
            rk.check_layout(top + rk.PAGE_BYTES, RD_LEN, [], rk.HIGH_SHIFT, rk.HIGH_ENDS[8])
        with self.assertRaisesRegex(rk.LayoutError, "past the DRAM bank end 0x200000000"):
            rk.check_layout(rk.high_mem_size(16), RD_LEN, [], rk.HIGH_SHIFT, rk.HIGH_ENDS[8])
        rk.gpu_pool_args(rk.GPU_MEMORY, 0x4000_0000, rk.high_mem_size(8))
        with self.assertRaisesRegex(rk.LayoutError, "cannot borrow"):
            rk.gpu_pool_args(rk.GPU_MEMORY, 0x1_8000_0000, rk.high_mem_size(8))

    def test_gpu_pool_is_outside_the_kernels_memory(self):
        block = rk.GPU_BLOCK
        for want in (0x4000_0000, 0x7000_1234, 0x8000_0000, 0x8000_0000 + block, 0xA000_0000, rk.GPU_MEMORY):
            with self.subTest(want=hex(want)):
                args = {k: int(v, 0) for k, v in (a.split("=") for a in rk.gpu_pool_args(want, 0x4000_0000).split())}
                base, size = args["malum_mali_pool"], args["malum_mali_pool_size"]
                gap, gap_size = args.get("malum_mali_gap", 0), args.get("malum_mali_gap_size", 0)
                self.assertEqual((base % block, size - gap_size), (0, want // block * block))
                self.assertLessEqual(base + size, min(rk.DRAM_LOW_END, rk.MALUM_LOW + rk.HIGH_SHIFT))
                self.assertGreaterEqual(base, 0x0940_0000)  # what Rockchip's firmware may keep
                self.assertEqual(args["malum_mali_borrow"], 0x4000_0000)
                if gap_size:  # the memory of the other drivers (orangepi_5_plus.sh)
                    self.assertLess(base, gap)
                    self.assertLessEqual(gap, 0x5040_0000)
                    self.assertGreaterEqual(gap + gap_size, 0x6500_0000 + (48 << 20))
                else:
                    self.assertGreaterEqual(base, 0x6500_0000 + (48 << 20))
        for bad in ((0,), (block - 1,), (rk.GPU_MEMORY + block,), (block, -1), (block, rk.HIGH_MEM_SIZE)):
            with self.subTest(bad=bad), self.assertRaises(rk.LayoutError):
                rk.gpu_pool_args(*bad)

    def test_high_memory_moves_every_physical_address(self):
        low, high = (rk.build_boot_args(1000, rk.MEM_SIZE, RD_LEN, "", s) for s in (0, rk.HIGH_SHIFT))
        diff = [i for i in range(0, 0x1000, 8) if low[i:i + 8] != high[i:i + 8]]
        self.assertEqual(diff, [16, 32])  # physBase, topOfKernelData
        for i in diff:
            self.assertEqual(struct.unpack_from("<Q", high, i)[0] - struct.unpack_from("<Q", low, i)[0], rk.HIGH_SHIFT)

    def test_unaligned_or_empty_size_rejected(self):
        for size in (0, -0x4000, rk.MEM_SIZE + 0x1000):
            with self.subTest(size=size), self.assertRaisesRegex(rk.LayoutError, "multiple of 16 KiB"):
                rk.check_layout(size, 0, [])

    def test_ramdisk_beyond_memory_rejected(self):
        small = rk.RD_PA - rk.PHYS_BASE + 0x40_0000
        with self.assertRaisesRegex(rk.LayoutError, "ramdisk ends"):
            rk.check_layout(small, RD_LEN, [])

    def test_firmware_regions(self):
        mem_end = rk.PHYS_BASE + rk.MEM_SIZE
        fine = [(0x0004_0000, 0x10_0000), (0x0840_0000, 0x200_0000), (mem_end + rk.PANIC_SIZE, 0x1_0000), (0x1_0000_0000, 0x1000)]
        rk.check_layout(rk.MEM_SIZE, RD_LEN, fine)
        for bad in ((rk.EL2_PA, 0x1000), (rk.MALUM_LOW - 0x1000, 0x2000), (mem_end - 0x1000, 0x1000),
                    (mem_end + rk.PANIC_SIZE - 0x1000, 0x1000),  # the panic log
                    (KC_PA, 0x10)):
            with self.subTest(region=[hex(v) for v in bad]), self.assertRaisesRegex(rk.LayoutError, "overlaps"):
                rk.check_layout(rk.MEM_SIZE, RD_LEN, [bad])
        with self.assertRaisesRegex(rk.LayoutError, "invalid reserved"):
            rk.check_layout(rk.MEM_SIZE, 0, [(0x1000, 0)])

    def test_parse_region(self):
        self.assertEqual(rk.parse_region("0x40000:0x10000"), (0x40000, 0x10000))
        with self.assertRaises(Exception):
            rk.parse_region("0x40000")


@unittest.skipUnless(rk.DT_IN.is_file(), f"{rk.DT_IN} not extracted")
class DeviceTreeContents(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.stock = rk.DT_IN.read_bytes()
        cls.blob = rk.build_device_tree(cls.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, RD_LEN, bytes(256))
        cls.dt = DeviceTree(cls.blob)

    def u64s(self, path, prop):
        value = self.dt.get(path, prop)
        return list(struct.unpack(f"<{len(value) // 8}Q", value))

    def test_deterministic_for_fixed_seed(self):
        again = rk.build_device_tree(self.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, RD_LEN, bytes(256))
        self.assertEqual(again, self.blob)

    def test_single_boot_cpu(self):
        self.assertEqual(self.dt.children["/device-tree/cpus"], ["/device-tree/cpus/cpu0"])
        cpu0 = "/device-tree/cpus/cpu0"
        self.assertEqual(self.dt.get(cpu0, "reg"), struct.pack("<I", 0))
        self.assertEqual(self.dt.get(cpu0, "state"), b"running\x00")
        for prop in ("timebase-frequency", "fixed-frequency"):
            self.assertEqual(self.u64s(cpu0, prop), [24_000_000])
        self.assertEqual(self.dt.get("/device-tree", "clock-frequency"), struct.pack("<I", 24_000_000))

    def test_interrupts_the_kext_asks_for(self):
        """Each node that a driver names is there, with level-triggered lines of the GIC's shared interrupts."""
        kext = Path(rk.__file__).resolve().parents[2] / "malum-kext"
        named = set(re.findall(r'"/arm-io/(malum-[a-z0-9]+)"', "".join(f.read_text() for f in kext.glob("*rk3588.cpp"))))
        self.assertIn("malum-vdec", named)
        self.assertIn("malum-rga", named)
        self.assertIn("malum-av1", named)
        for name in named:
            lines = struct.iter_unpack("<II", self.dt.get(f"/device-tree/arm-io/{name}", "interrupts"))
            self.assertTrue(all(32 <= line < 512 and level == 1 for line, level in lines), name)

    def test_a76_cpus(self):
        dt = DeviceTree(rk.build_device_tree(self.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, RD_LEN, bytes(256),
                                             cpus=rk.A76_CORES))
        nodes = dt.children["/device-tree/cpus"]
        self.assertEqual(nodes, [f"/device-tree/cpus/cpu{i}" for i in range(4)])
        for i, node in enumerate(nodes):
            self.assertEqual(dt.get(node, "reg"), struct.pack("<I", 4 + i))  # the stub's virtual MPIDR Aff0
            self.assertEqual(dt.get(node, "cpu-id"), struct.pack("<I", i))
            self.assertEqual(dt.get(node, "state"), b"running\x00" if i == 0 else b"waiting\x00")
            self.assertEqual(dt.get(node, "clock-frequency"), struct.pack("<Q", rk.A76_NOMINAL_HZ))

    def test_display_node(self):
        path = "/device-tree/arm-io/disp0"
        self.assertNotIn(path, self.dt.children["/device-tree/arm-io"])
        dt = DeviceTree(rk.build_device_tree(self.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, RD_LEN, bytes(256),
                                             display=True))
        self.assertEqual(dt.get(path, "device_type"), b"display-subsystem\x00")

    def test_dram_vendor(self):
        self.assertEqual(self.dt.get("/device-tree/chosen", "dram-vendor").strip(b"\x00"), b"")  # empty in Apple's
        dt = DeviceTree(rk.build_device_tree(self.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, RD_LEN, bytes(256),
                                             dram_vendor="Maker"))
        self.assertEqual(dt.get("/device-tree/chosen", "dram-vendor"), b"Maker\x00")

    def test_boot_uuid(self):
        self.assertNotIn("boot-uuid", self.dt.nodes["/device-tree/chosen"])
        value = uuid.UUID("01234567-89ab-cdef-0123-456789abcdef")
        args = (self.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, 0, bytes(256))
        dt = DeviceTree(rk.build_device_tree(*args, root_matching=b"<dict/>\x00", boot_uuid=value))
        self.assertEqual(dt.get("/device-tree/chosen", "boot-uuid"), b"01234567-89AB-CDEF-0123-456789ABCDEF\x00")
        with self.assertRaises(rk.LayoutError):
            rk.build_device_tree(*args, boot_uuid=value)

    def test_bad_cpu_sets_rejected(self):
        for cpus in ((), (4, 4), (8,), (-1,)):
            with self.subTest(cpus=cpus), self.assertRaises(rk.LayoutError):
                rk.build_device_tree(self.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, RD_LEN, bytes(256),
                                     cpus=cpus)

    def test_mmio_addresses(self):
        self.assertEqual(self.u64s("/device-tree/arm-io", "ranges"), [0, 0xF000_0000, 0x1000_0000])
        base = 0xF000_0000
        uart, size = self.u64s("/device-tree/arm-io/uart0", "reg")
        self.assertEqual((base + uart, size), (0xFEB5_0000, 0x1000))
        gic = self.u64s("/device-tree/arm-io/gic", "reg")
        self.assertEqual([base + gic[0], gic[1], base + gic[2], gic[3], base + gic[4], gic[5]],
                         [0xFE60_0000, 0x1_0000, 0xFE68_0000, 0x10_0000, 0xFE64_0000, 0x2_0000])
        self.assertEqual(gic[3] % 0x2_0000, 0, "AppleARMGICv3 panics unless GICR is a multiple of 128 KiB")
        self.assertIn(b"ARM,gicv3", self.dt.get("/device-tree/arm-io/gic", "compatible"))

    def test_no_stock_device_left_in_the_mmio_window(self):
        # Every remaining /arm-io child with a reg is one we placed; the rest would hit RK3588 peripherals.
        with_reg = [c.rsplit("/", 1)[1] for c in self.dt.children["/device-tree/arm-io"] if "reg" in self.dt.nodes[c]]
        self.assertEqual(sorted(with_reg), ["gic", "uart0"])
        self.assertNotIn("/device-tree/port-virtual-1", self.dt.children["/device-tree"])

    def test_memory_and_ramdisk(self):
        self.assertEqual(self.u64s("/device-tree/memory", "reg"), [rk.PHYS_BASE, rk.MEM_SIZE])
        self.assertEqual(self.u64s("/device-tree/chosen", "dram-size"), [rk.MEM_SIZE + rk.PANIC_SIZE])
        # The panic log: RAM right behind what the kernel manages, and inside what it takes for RAM.
        self.assertEqual(self.u64s("/device-tree/pram", "reg"), [rk.PHYS_BASE + rk.MEM_SIZE, rk.PANIC_SIZE])
        self.assertEqual(self.dt.get("/device-tree/chosen", "embedded-panic-log-size"), struct.pack("<I", rk.PANIC_SIZE))
        self.assertEqual(self.u64s("/device-tree/chosen/memory-map", "TrustCache"), [rk.TC_PA, TC_LEN])
        self.assertEqual(self.u64s("/device-tree/chosen", "boot-ramdmg-extents"), [rk.RD_PA, RD_LEN])
        no_rd = DeviceTree(rk.build_device_tree(self.stock, rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, TC_LEN, 0, bytes(256)))
        self.assertNotIn("boot-ramdmg-extents", no_rd.nodes["/device-tree/chosen"])

    def test_nvram_bank_for_the_kext(self):
        chosen = self.dt.nodes["/device-tree/chosen"]
        self.assertEqual(chosen["malum-nvram-bank"].value, chosen["nvram-proxy-data"].value)

    def test_no_sep_or_xart(self):
        self.assertNotIn("has-xart", self.dt.nodes.get("/device-tree/defaults", {}))
        self.assertEqual(self.dt.get("/device-tree/product", "product-soc-name"), b"Rockchip RK3588\x00")


class BootArgs(unittest.TestCase):
    def test_fields(self):
        ba = rk.build_boot_args(51884, rk.MEM_SIZE, RD_LEN, "cpus=1")
        self.assertEqual(len(ba), 0x1000)
        self.assertEqual(struct.unpack_from("<HH", ba, 0), (2, 2))
        virt, phys, mem, top_kd = struct.unpack_from("<QQQQ", ba, 8)
        self.assertEqual((virt, phys, mem), (rk.VIRT_BASE, rk.PHYS_BASE, rk.MEM_SIZE))
        self.assertEqual(top_kd % 0x40_0000, 0)
        self.assertGreaterEqual(top_kd, rk.RD_PA + RD_LEN)
        self.assertEqual(struct.unpack_from("<Q", ba, 0x60)[0], rk.VIRT_BASE + rk.DT_PA - rk.PHYS_BASE)
        self.assertEqual(struct.unpack_from("<I", ba, 0x68)[0], 51884)
        cmdline = ba[0x6C:ba.index(b"\x00", 0x6C)].decode()
        self.assertTrue(cmdline.startswith("debug=0x14a serial=3"))
        self.assertEqual(int(cmdline.split()[0].split("=")[1], 0) & 0x4, 0, "after a panic the kernel would wait for a debugger")
        self.assertTrue(cmdline.endswith("cpus=1 rd=disk1s1 -s"))
        self.assertEqual(struct.unpack_from("<Q", ba, 0x478)[0], rk.MEM_SIZE + rk.PANIC_SIZE)  # the same as dram-size

    def test_without_ramdisk(self):
        ba = rk.build_boot_args(1000, rk.MEM_SIZE)
        top_kd = struct.unpack_from("<Q", ba, 32)[0]
        self.assertEqual(top_kd, (rk.BA_PA + 0x1_0000 + 0x3F_FFFF) & ~0x3F_FFFF)
        self.assertNotIn(b"rd=", ba)

    def test_overlong_cmdline_rejected(self):
        with self.assertRaisesRegex(rk.LayoutError, "boot-args"):
            rk.build_boot_args(1000, rk.MEM_SIZE, 0, "x" * 1000)


if __name__ == "__main__":
    unittest.main()
