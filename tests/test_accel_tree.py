#!/usr/bin/env python3
"""The tree of boxes in an acceleration structure (malum-metal/programs/accel_tree.c), compiled for this machine."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCES = [ROOT / "tests/accel_tree_driver.c", ROOT / "malum-metal/programs/accel_tree.c"]


class AccelTreeTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "no C compiler")
    def test_trees_and_transforms(self):
        with tempfile.TemporaryDirectory() as directory:
            program = Path(directory) / "accel_tree"
            subprocess.run(
                ["cc", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Wall", "-Wextra", "-Werror",
                 f"-I{ROOT / 'malum-metal/programs'}", *map(str, SOURCES), "-lm", "-o", str(program)],
                check=True,
            )  # fmt: skip
            run = subprocess.run([str(program)], capture_output=True, text=True, timeout=120)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertEqual(run.stdout.count("OK"), 6, run.stdout)

    def test_layout_is_the_shaders(self):
        """The words of a structure are written down twice: here and in the shader reader's patch."""
        ours = (ROOT / "malum-metal/programs/accel_tree.h").read_text()
        theirs = (ROOT / "malum-metal/rwa/patches/0010-programs.patch").read_text()
        for mine, other in (
            ("ACCEL_HEAD_WORDS = 16", "RAY_HEAD_WORDS = 16"),
            ("ACCEL_NODE_WORDS = 16", "RAY_NODE_WORDS = 16"),
            ("ACCEL_PRIMITIVE_WORDS = 12", "RAY_PRIMITIVE_WORDS = 12"),
            ("ACCEL_INSTANCE_WORDS = 32", "RAY_INSTANCE_WORDS = 32"),
            ("ACCEL_TO_WORLD = 12", "RAY_INSTANCE_TO_WORLD = 12"),
            ("ACCEL_OF = 24", "RAY_INSTANCE_ADDRESS = 24"),
        ):
            self.assertIn(mine, ours)
            self.assertIn(other, theirs)


if __name__ == "__main__":
    unittest.main()
