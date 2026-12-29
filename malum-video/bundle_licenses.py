#!/usr/bin/env python3
"""The licence texts that go into the plug-in's bundle: bundle_licenses.py MPP OBJ > Licenses.txt

MPP: its source; OBJ: the directory with the compiler's lists of what each object was made from (-MD).
A file that has neither SPDX's name of a licence nor the Apache licence's usual header is quoted with its own notice.
"""

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
APACHE = "Licensed under the Apache License, Version 2.0"
COPYRIGHT = re.compile(r"copyright\s*(?:\(c\)\s*)?\d{4}.*", re.IGNORECASE)


def sources(mpp: Path, objects: Path) -> list[Path]:
    """The files of MPP in the plug-in, by the compiler's own lists."""
    found = set()
    for listed in sorted(objects.glob("*.d")):
        for name in listed.read_text().replace("\\\n", " ").split(":", 1)[1].split():
            path = (mpp / name).resolve()
            if path.is_relative_to(mpp):
                found.add(path)
    return sorted(found)


def text(mpp: Path, files: list[Path]) -> str:
    holders, licences, quoted = set(), {}, []
    for path in files:
        source = path.read_text(errors="replace")
        head = source[:4000]
        spdx = re.search(r"SPDX-License-Identifier:\s*(.*?)\s*(?:\*/|\n)", head)
        name = spdx[1] if spdx else "Apache-2.0" if APACHE in head else None
        if name:
            licences.setdefault(name, []).append(path)
            holders.update(line.strip(" */") for line in COPYRIGHT.findall(head))
            continue
        notice = [c for c in re.findall(r"/\*.*?\*/", head, re.DOTALL) if "Permission is hereby granted" in c]
        if not notice:
            raise SystemExit(f"{path}: no licence that this script knows")
        quoted.append(f"{path.relative_to(mpp)}:\n\n{notice[0]}")
    counts = "\n".join(f"  {len(names)} files: {name}" for name, names in sorted(licences.items()))
    full = [(mpp / "LICENSES" / name).read_text().split("License-Text:", 1)[1].strip() for name in ("Apache-2.0", "MIT")]
    webkit = re.search(r"/\*.*?\*/", (HERE / "vt_decoder_spi.h").read_text(), re.DOTALL)
    assert webkit
    rule = "\n\n" + "=" * 78 + "\n\n"
    return rule.join([
        "MalumVideoDecoder: the licences of what others wrote in it\n\n"
        "It contains Rockchip's MPP, https://github.com/rockchip-linux/mpp, changed for macOS: malum-video/mpp-macos.patch\n"
        f"and mpp_malum.c in Project Malum have the changes. Its files:\n\n{counts}\n\n" + "\n".join(sorted(holders)),
        *full, *quoted, "Declarations that follow WebKit's (vt_decoder_spi.h):\n\n" + webkit[0],
    ]) + "\n"


if __name__ == "__main__":
    root = Path(sys.argv[1]).resolve()
    used = sources(root, Path(sys.argv[2]))
    if not used:
        sys.exit("no lists of the compiler in " + sys.argv[2])
    sys.stdout.write(text(root, used))
