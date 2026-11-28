#!/usr/bin/env python3
"""Gzip-pack the compiled Out on Parole WebAssembly port (index.html, outonparole.js, outonparole.wasm)
into include/web_bundle.h as PROGMEM arrays for ESP32-S3."""

import gzip
import pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
PORT_WEB = ROOT / "port" / "build" / "web"
if not (PORT_WEB / "outonparole.wasm").is_file():
    PORT_WEB = pathlib.Path("/home/arcioth/Documents/outonparole-port/build/web")
DST = ROOT / "include" / "web_bundle.h"

ASSETS = [
    ("INDEX_HTML", PORT_WEB / "index.html"),
    ("GAME_JS", PORT_WEB / "outonparole.js"),
    ("GAME_WASM", PORT_WEB / "outonparole.wasm"),
]


def emit_array(name: str, raw: bytes) -> tuple[str, int]:
    gz = gzip.compress(raw, compresslevel=9, mtime=0)
    lines = [
        f"static const size_t {name}_RAW_LEN = {len(raw)};",
        f"static const size_t {name}_GZ_LEN = {len(gz)};",
        f"static const uint8_t {name}_GZ[] PROGMEM = {{",
    ]
    for i in range(0, len(gz), 24):
        lines.append("    " + ",".join(f"0x{b:02x}" for b in gz[i : i + 24]) + ",")
    lines.append("};")
    lines.append("")
    return "\n".join(lines), len(gz)


def main() -> None:
    DST.parent.mkdir(parents=True, exist_ok=True)
    parts = [
        "#pragma once",
        "#include <pgmspace.h>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
    ]
    total_gz = 0
    for name, src in ASSETS:
        raw = src.read_bytes()
        code, gz_len = emit_array(name, raw)
        parts.append(code)
        total_gz += gz_len
        print(f"[pack_web] {src.name}: {len(raw)} B -> {gz_len} B gz")
    DST.write_text("\n".join(parts), encoding="utf-8")
    print(f"[pack_web] total gzipped payload: {total_gz} B -> {DST}")


if __name__ == "__main__":
    main()
