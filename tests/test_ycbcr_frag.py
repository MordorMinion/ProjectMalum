"""malum_gpud's shader for video pictures (malum-metal/rwa/ycbcr_frag.ll), run on this computer with a small texture unit."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CLANG = shutil.which("clang")
UNIT = """
declare <4 x float> @host_sample(ptr, float, float)
define { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2), <2 x float> %at, i1, <2 x i32>, i1, float, float, i32) {
  %p = addrspacecast ptr addrspace(1) %t to ptr
  %u = extractelement <2 x float> %at, i64 0
  %v = extractelement <2 x float> %at, i64 1
  %c = call <4 x float> @host_sample(ptr %p, float %u, float %v)
  %r = insertvalue { <4 x float>, i8 } zeroinitializer, <4 x float> %c, 0
  ret { <4 x float>, i8 } %r
}
declare float @llvm.vector.reduce.fadd.v4f32(float, <4 x float>)
define float @air.dot.v4f32(<4 x float> %a, <4 x float> %b) {
  %m = fmul <4 x float> %a, %b
  %s = call float @llvm.vector.reduce.fadd.v4f32(float 0.0, <4 x float> %m)
  ret float %s
}
"""


@unittest.skipUnless(CLANG, "no clang")
class YcbcrFragTest(unittest.TestCase):
    def test_every_format(self) -> None:
        shader = (ROOT / "malum-metal/rwa/ycbcr_frag.ll").read_text()
        shader = re.sub(r"^(target|declare|!air).*\n", "", shader, flags=re.M) + UNIT
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = Path(tmp) / "shader.ll", Path(tmp) / "ycbcr"
            source.write_text(shader)
            subprocess.run([CLANG, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-multichar",
                            "-Wno-four-char-constants", "-Wno-override-module", "-I", ROOT / "malum-metal", source,
                            ROOT / "tests/ycbcr_frag_driver.c", "-lm", "-o", exe], check=True)
            out = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual((out.returncode, out.stdout), (0, "ok\n"), out.stdout + out.stderr)


if __name__ == "__main__":
    unittest.main()
