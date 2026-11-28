#!/usr/bin/env python3
"""Compress web/index.html into include/webpage.h as a PROGMEM gzip byte array."""

import gzip
import pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "web" / "index.html"
DST = ROOT / "include" / "webpage.h"


def main() -> None:
    raw = SRC.read_bytes()
    gz = gzip.compress(raw, compresslevel=9, mtime=0)
    DST.parent.mkdir(parents=True, exist_ok=True)

    lines = [
        "#pragma once",
        "#include <pgmspace.h>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        f"static const size_t WEBPAGE_RAW_LEN = {len(raw)};",
        f"static const size_t WEBPAGE_GZ_LEN = {len(gz)};",
        "static const uint8_t WEBPAGE_GZ[] PROGMEM = {",
    ]

    for i in range(0, len(gz), 16):
        chunk = ", ".join(f"0x{b:02x}" for b in gz[i : i + 16])
        lines.append(f"    {chunk},")

    lines.append("};")
    lines.append("")

    DST.write_text("\n".join(lines), encoding="utf-8")
    ratio = (1.0 - len(gz) / max(1, len(raw))) * 100.0
    print(f"[pack_web] {SRC.name}: {len(raw)} B -> {len(gz)} B ({ratio:.1f}% saved) -> {DST}")


if __name__ == "__main__":
    main()
