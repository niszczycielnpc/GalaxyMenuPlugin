#!/usr/bin/env python3
"""Puts etaHEN's plugin header in front of the ELF: GLXY00001.elf -> GLXY00001.plugin

etaHEN also takes plain .elf files, but it files all of those under one name and stops the
last one when the next starts. With the header the menu has a name of its own.
Header: "etaHEN_PLUGIN\\0", title ID (AAAA00000\\0), version (n.nn\\0) - 29 bytes.
"""
import re
import sys


def main() -> int:
    source, target, title_id, version = sys.argv[1:]
    if not re.fullmatch(r"[A-Z]{4}[0-9]{5}", title_id):
        sys.exit(f"bad title ID: {title_id}")
    if not re.fullmatch(r"[0-9]\.[0-9]{2}", version):
        sys.exit(f"etaHEN wants a version like 1.23, not {version}")
    with open(source, "rb") as f:
        elf = f.read()
    if elf[:4] != b"\x7fELF":
        sys.exit(f"{source} is not an ELF file")
    header = b"etaHEN_PLUGIN\0" + title_id.encode() + b"\0" + version.encode() + b"\0"
    assert len(header) == 29
    with open(target, "wb") as f:
        f.write(header + elf)
    return 0


if __name__ == "__main__":
    sys.exit(main())
