#!/usr/bin/env python3
"""malum-metal/rwa/mk_manifest.py: which constants a specialisation gets from a capture."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL = Path(__file__).resolve().parent.parent / "malum-metal" / "rwa" / "mk_manifest.py"

LL = """\
!1 = !{ptr addrspace(2) @a, !"bool", !"fc_generic", i32 0, i1 true}
!2 = !{ptr addrspace(2) @b, !"uchar", !"fc_texcoord_count0", i32 53, i1 false}
"""
# The c lines are looked up by the constants object's address; here they are those of an earlier object.
INDEX = """\
1 WindowServer spec L1 base=vert name=VfxU10Xh vals=MTLFunctionConstantValuesInternal n=2
1 WindowServer c -1 53 00 fc_generic
1 WindowServer c -1 49 00 fc_texcoord_count0
"""
DESCRIPTION = """\
    "named constants" =     (
        "name: fc_generic; type: MTLDataTypeBool; value: (0)",
        "name: fc_texcoord_count0; type: MTLDataTypeUChar; value: (1)"
    );
"""


class MkManifest(unittest.TestCase):
    def constants(self, description: str | None) -> dict[str, str]:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "index.txt").write_text(INDEX)
            (root / "ll_vert.txt").write_text(LL)
            if description is not None:
                (root / "spec_VfxU10Xh.txt").write_text(description)
            subprocess.run([sys.executable, str(TOOL), tmp, tmp, str(root / "out")], check=True, capture_output=True)
            kind, name, base, *args = (root / "out").read_text().split()
        self.assertEqual((kind, name, base), ("S", "VfxU10Xh", "vert"))
        return dict(a.split("=") for a in args)

    def test_description_wins_over_c_lines(self) -> None:
        self.assertEqual(self.constants(DESCRIPTION), {"0": "00", "53": "01"})

    def test_c_lines_used_without_a_usable_description(self) -> None:
        for description in (None, "<MTLFunctionConstantValues: 0x1>\n"):
            with self.subTest(description=description):
                self.assertEqual(self.constants(description), {"0": "00", "53": "00"})


if __name__ == "__main__":
    unittest.main()
