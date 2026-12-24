"""malum-metal/rwa/pipeline_text.h, with which the daemon learns pipelines, gives the lines of mk_manifest.py."""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

RWA = Path(__file__).resolve().parents[1] / "malum-metal" / "rwa"
CC = shutil.which("cc")
CONSTANTS = {"fc_flag": 3, "fc_mode": 5, "fc_swizzle": 11, "fc_scale": 40, "fc_wide": 41}
VALUES = """<MTLFunctionConstantValuesInternal: 0x1>
{
    "index constants" =     (
        "index: 7; type: MTLDataTypeShort; value: (-2)"
    );
    "named constants" =     (
        "name: fc_flag; type: MTLDataTypeBool; value: (1)",
        "name: fc_mode; type: MTLDataTypeUChar; value: (63)",
        "name: fc_not_in_this_function; type: MTLDataTypeUInt; value: (9)",
        "name: fc_scale; type: MTLDataTypeFloat; value: (0.5)",
        "name: fc_swizzle; type: MTLDataTypeUChar4; value: (0, 1, 2, 255)",
        "name: fc_wide; type: MTLDataTypeUInt2; value: (4000000000, 1)"
    );
}"""
PIPELINE = """label test.Pipe_A
color 0 fmt=115 blend=1 op=0 aop=0 srgb=1 drgb=5 salpha=1 dalpha=5 mask=15
depth fmt=0 stencil fmt=0 samples=1
attr 0 fmt=31 off=0 buf=1
attr 3 fmt=27 off=32 buf=1
layout 1 stride=48 step=1 rate=1
"""
PROGRAM = r"""
#include "pipeline_text.h"
int main(int argc, char **argv) {
    static const struct constant_name names[] = {%s};
    static char out[4096];
    const size_t cap = argc > 6 ? (size_t)atoi(argv[6]) : sizeof out;
    const size_t n = argv[1][0] == 'S' ? function_line(out, cap, argv[2], argv[3], argv[4], names, %d)
                                       : pipeline_line(out, cap, argv[2], argv[3], argv[4], argv[5]);
    if (n != strlen(out) * (n != 0)) return 2;
    fwrite(out, 1, n, stdout);
    return n == 0;
}
"""


@unittest.skipUnless(CC, "needs a C compiler")
class PipelineText(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory()
        cls.path = Path(cls.directory.name)
        names = ", ".join('{"%s", %d}' % item for item in CONSTANTS.items())
        (cls.path / "t.c").write_text(PROGRAM % (names, len(CONSTANTS)))
        build = [CC, "-Wall", "-Werror", "-fsanitize=address,undefined", f"-I{RWA}", str(cls.path / "t.c"), "-o"]
        if subprocess.run([*build, str(cls.path / "t")], capture_output=True).returncode:
            build.remove("-fsanitize=address,undefined")
            subprocess.run([*build, str(cls.path / "t")], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def run_c(self, *args):
        return subprocess.run([str(self.path / "t"), *args], capture_output=True, text=True)

    def test_same_lines_as_mk_manifest(self):
        capture, listing = self.path / "capture", self.path / "ll"
        capture.mkdir()
        listing.mkdir()
        (listing / "ll_base_frag.txt").write_text("".join(
            '!%d = !{ptr addrspace(2) @x, !"uchar", !"%s", i32 %d, i1 true}\n' % (i, name, index)
            for i, (name, index) in enumerate(CONSTANTS.items())))
        (capture / "spec_Special.txt").write_text(VALUES)
        (capture / "pso_test-Pipe_A.txt").write_text(PIPELINE)
        (capture / "index.txt").write_text(
            "9 WindowServer spec L1 base=base_frag name=Special vals=X n=0\n9 WindowServer fn L1 plain_vert\n"
            "9 WindowServer pso label=test.Pipe_A v=L1:plain_vert f=L1:Special\n")
        subprocess.run([sys.executable, str(RWA / "mk_manifest.py"), str(capture), str(listing), str(self.path / "m")],
                       check=True, capture_output=True)
        lines = {line.split()[1]: line.split() for line in (self.path / "m").read_text().splitlines()}
        special = self.run_c("S", "Special", "base_frag", VALUES).stdout.split()
        self.assertEqual(sorted(special), sorted(lines["Special"]))
        self.assertIn("40=0000003f", special)
        self.assertIn("7=feff", special)
        self.assertEqual(self.run_c("S", "plain_vert", "plain_vert", "").stdout.split(), lines["plain_vert"])
        pipe = self.run_c("P", "test.Pipe_A", "plain_vert", "Special", PIPELINE).stdout.split()
        self.assertEqual(pipe, lines["test.Pipe_A"])

    def test_refusals(self):
        unknown = VALUES.replace("MTLDataTypeFloat", "MTLDataTypeFloat4x4")
        self.assertEqual(self.run_c("S", "Special", "base_frag", unknown).returncode, 1)
        self.assertEqual(self.run_c("S", "two words", "base_frag", "").returncode, 1)
        self.assertEqual(self.run_c("S", "line\nP", "base_frag", "").returncode, 1)
        self.assertEqual(self.run_c("P", "a", "b", "c", "label a\n").returncode, 1)
        whole = len(self.run_c("S", "Special", "base_frag", VALUES).stdout)
        for cap in range(1, whole + 1):
            self.assertEqual(self.run_c("S", "Special", "base_frag", VALUES, "", str(cap)).returncode, 1, cap)
        self.assertEqual(self.run_c("S", "Special", "base_frag", VALUES, "", str(whole + 1)).returncode, 0)


if __name__ == "__main__":
    unittest.main()
