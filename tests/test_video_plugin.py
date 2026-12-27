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
        (decoder,) = info["CMClassImplementations"]
        source = (VIDEO / "plugin.c").read_text()
        self.assertRegex(source, rf"visibility\(\"default\"\)\)\) OSStatus {decoder['CMFactoryFunction']}\(")
        matching = decoder["CMMatchingInfo"]
        self.assertEqual(matching["VTCodecType"], ["avc1", "hvc1", "vp09"])
        self.assertGreater(matching["VTRating"], 400)  # Apple's own have 200 and 400
        self.assertIn("arm64e", decoder["CMExecutableArchitectures"])
        build = (VIDEO / "build_plugin.sh").read_text()
        self.assertIn(f"Contents/MacOS/{info['CFBundleExecutable']}", build)

    def test_client_types_differ(self) -> None:
        types = [
            re.search(rf"#define {name} (0x[0-9a-f]+)u", (ROOT / "malum-kext" / header).read_text())
            for name, header in (("MALI_CLIENT_TYPE", "mali_uapi.h"), ("VDEC_CLIENT_TYPE", "vdec_uapi.h"))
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


if __name__ == "__main__":
    unittest.main()
