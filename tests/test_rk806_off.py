"""rk806_off.h: the RK3588 boards are switched off through their power chip, and only through that one."""

import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class Rk806Off(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.model = Path(cls.directory.name) / "model"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "malum-xlate"), "-o", str(cls.model),
                        str(ROOT / "tests/rk806_off_model.c")], check=True)

    def lines(self, chip: str) -> list[str]:
        return subprocess.run([str(self.model), chip], check=True, capture_output=True, text=True).stdout.splitlines()

    def test_sets_only_dev_off(self) -> None:
        self.assertEqual(self.lines("8061"), ["pins ff00110", "pins f0f01010", "write 72 = 21", "returned 8061"])

    def test_another_chip_is_left_alone(self) -> None:
        self.assertEqual([line for line in self.lines("8090") if "pins" not in line], ["returned 8090"])

    def test_no_answer_ends(self) -> None:
        self.assertEqual([line for line in self.lines("none") if "pins" not in line], ["returned 0"])


if __name__ == "__main__":
    unittest.main()
