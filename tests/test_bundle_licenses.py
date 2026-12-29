"""malum-video/bundle_licenses.py: what goes into the plug-in's bundle beside the program."""

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "malum-video"))
import bundle_licenses  # noqa: E402

GRANT = "/*\n * Copyright 1999 Somebody\n * Permission is hereby granted, free of charge\n */\n"


class Notices(unittest.TestCase):
    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.mpp = Path(directory.name).resolve() / "mpp"
        files = {"a.c": "/* SPDX-License-Identifier: Apache-2.0 OR MIT */\n/*\n * Copyright (c) 2024 Maker One\n */\n",
                 "b.c": "/*\n * Copyright 2015 Maker Two\n *\n * Licensed under the Apache License, Version 2.0 (the \"License\");\n */\n",
                 "c.h": "/* \\file c.h */\n" + GRANT, "unused.h": "/* nothing */\n",
                 "LICENSES/Apache-2.0": "Usage-Guide:\nLicense-Text:\n\nTHE APACHE TEXT\n", "LICENSES/MIT": "License-Text:\n\nTHE MIT TEXT\n"}
        for name, content in files.items():
            path = self.mpp / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content)

    def test_only_what_was_compiled(self) -> None:
        objects = self.mpp.parent / "obj"
        objects.mkdir()
        (objects / "a.d").write_text("a.o: a.c \\\n  c.h /usr/include/stdio.h\n")
        self.assertEqual([p.name for p in bundle_licenses.sources(self.mpp, objects)], ["a.c", "c.h"])

    def test_text(self) -> None:
        text = bundle_licenses.text(self.mpp, [self.mpp / n for n in ("a.c", "b.c", "c.h")])
        for part in ("1 files: Apache-2.0\n", "1 files: Apache-2.0 OR MIT", "Copyright (c) 2024 Maker One", "Copyright 2015 Maker Two",
                     "THE APACHE TEXT", "THE MIT TEXT", "c.h:\n\n" + GRANT.strip(), "Copyright (C) 2018-2020 Apple Inc."):
            self.assertIn(part, text)
        self.assertNotIn("Usage-Guide", text)

    def test_a_file_without_a_licence_stops_the_build(self) -> None:
        with self.assertRaises(SystemExit):
            bundle_licenses.text(self.mpp, [self.mpp / "unused.h"])


if __name__ == "__main__":
    unittest.main()
