"""malum-video: what macOS reads about the plug-in fits the code, and the driver's client types differ."""

import plistlib
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VIDEO = ROOT / "malum-video"


class VideoPlugin(unittest.TestCase):
    def test_factory_and_codecs(self) -> None:
        info = plistlib.loads((VIDEO / "Info.plist").read_bytes())
        decoders = info["CMClassImplementations"]
        source = (VIDEO / "plugin.c").read_text()
        self.assertEqual(len({decoder["CMClassImplementationID"] for decoder in decoders}), len(decoders))
        for decoder in decoders:
            self.assertRegex(source, rf"visibility\(\"default\"\)\)\) OSStatus {decoder['CMFactoryFunction']}\(")
            self.assertGreater(decoder["CMMatchingInfo"]["VTRating"], 400)  # Apple's own have 200 and 400
            self.assertTrue(decoder["CMMatchingInfo"]["VTIsHardwareAccelerated"])
            self.assertIn("arm64e", decoder["CMExecutableArchitectures"])
        codecs = [codec for decoder in decoders for codec in decoder["CMMatchingInfo"]["VTCodecType"]]
        self.assertEqual(sorted(codecs), ["av01", "avc1", "hvc1", "vp09"])
        build = (VIDEO / "build_plugin.sh").read_text()
        self.assertIn(f"Contents/MacOS/{info['CFBundleExecutable']}", build)

    def test_levels_of_hevc(self) -> None:
        """Without them macOS says 5.0, and Safari refuses 3840x2160 with 60 pictures a second (5.1, 30 times that is 153)."""
        info = plistlib.loads((VIDEO / "Info.plist").read_bytes())
        for decoder in info["CMClassImplementations"]:
            matching = decoder["CMMatchingInfo"]
            if matching["VTCodecType"] != ["hvc1"]:
                self.assertNotIn("VTPerProfileDetails", matching)  # they would count for every codec of the entry
                continue
            self.assertEqual(matching["VTSupportedProfileArray"], [1, 2])  # Main, Main 10
            self.assertEqual(sorted(matching["VTPerProfileDetails"]), ["1", "2"])
            for levels in matching["VTPerProfileDetails"].values():
                self.assertEqual((levels["VTMaxPlaybackLevel"], levels["VTMaxDecodeLevel"]), (153, 156))

    def test_client_types_differ(self) -> None:
        types = [
            re.search(rf"#define {name} (0x[0-9a-f]+)u", (ROOT / "malum-kext" / header).read_text())
            for name, header in (("MALI_CLIENT_TYPE", "mali_uapi.h"), ("VDEC_CLIENT_TYPE", "rk3588_vdec_uapi.h"))
        ]
        self.assertTrue(all(types))
        self.assertEqual(len({t[1] for t in types if t}), 2)

    def test_semaphores_are_not_macos_own(self) -> None:
        """macOS's sem_init() only fails; MPP's threads then run into each other."""
        shim = (VIDEO / "shim" / "semaphore.h").read_text()
        self.assertIn("dispatch_semaphore_create(0)", shim)
        self.assertIn('-I "$HERE/shim"', (VIDEO / "build_mpp.sh").read_text())

    def test_mpp_tells_what_is_cropped_at_the_left_and_the_top(self) -> None:
        """Without it such films are shown shifted. The board's tests decode one; this keeps the patch from losing it."""
        patch = (VIDEO / "mpp-macos.patch").read_text()
        for line in ("+                impl->offset_x = 2 * p_Vid->active_sps->frame_crop_left_offset;",
                     "+            mpp_frame_set_offset_x(frame->frame, p->sps->output_window.left_offset);"):
            self.assertIn(line, patch)

    def test_mpp_knows_the_size_of_av1_pictures(self) -> None:
        """MPP took the coded width for the picture's, the picture's for the coded one, and left the last row and column of odd sizes
        out. The board's tests decode such films."""
        patch = (VIDEO / "mpp-macos.patch").read_text()
        for line in ("+    mpp_frame_set_width(frame->f, s->upscaled_width);",
                     "+            pp->frame_refs[i].coded_width = h->ref_s[is_rk3588 ? ref_idx : i].frame_width;",
                     "+    regs->vdpu_av1d_pp_cfg.swreg332.sw_pp_out_width = MPP_ALIGN(dxva->upscaled_width, 2);"):
            self.assertIn(line, patch)

    def test_av1_registers_are_within_a_job(self) -> None:
        source = (VIDEO / "mpp_malum.c").read_text()
        count = re.search(r"VDEC_AV1_REGISTERS = (\d+)", (ROOT / "malum-kext" / "vdec_uapi.h").read_text())
        table = re.search(r"kAv1Buffers\[\] = \{([^}]*)\}", source)
        assert count and table
        registers = [int(n) for n in table[1].replace(",", " ").split()]
        self.assertEqual(registers, sorted(set(registers)))
        self.assertLess(registers[-1], int(count[1]))
        self.assertGreater(registers[0], 1)


if __name__ == "__main__":
    unittest.main()
