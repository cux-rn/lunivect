#!/usr/bin/env python3
"""What is in a program or library for macOS or iOS, from the map of Apple's linker (`-Wl,-map,<file>`).

The same report as ld_map_size_breakdown.py (Linux) and map_size_breakdown.py (Windows), so that size_diff.py can compare two of them. Every byte
of a section belongs to one module, or is filling between two symbols; if that does not add up, it is an error.

Uses only Python stdlib.
SPDX-License-Identifier: MIT
"""
from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Tuple

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import ld_map_size_breakdown as ld  # noqa: E402

ATTRIBUTION_VERSION = 1

_FILE_RE = re.compile(r"^\[\s*(\d+)\]\s+(.*)$")
_SECTION_RE = re.compile(r"^0x([0-9A-Fa-f]+)\s+0x([0-9A-Fa-f]+)\s+(\S+)\s+(\S+)\s*$")
_SYMBOL_RE = re.compile(r"^0x([0-9A-Fa-f]+)\s+0x([0-9A-Fa-f]+)\s+\[\s*(\d+)\]\s?(.*)$")
# "/lib/libx.a[12](a.o)", as the linker since Xcode 15 writes it, and "/lib/libx.a(a.o)"
_MEMBER_RE = re.compile(r"\.a\[\d+\]\(")

_CODE = {"__text", "__stubs", "__stub_helper", "__auth_stubs", "__objc_stubs", "__init_offsets"}
_EMPTY_IN_FILE = {"__bss", "__common", "__thread_bss"}
_UNWIND = {"__unwind_info", "__eh_frame", "__gcc_except_tab"}


def bucket(segment: str, section: str) -> str:
    if section in _EMPTY_IN_FILE:
        return "bss"
    if segment == "__TEXT":
        return "text" if section in _CODE else "rdata"
    if section in ("__const", "__cfstring"):
        return "rdata"
    return "data"


def owner(section: str, path: str, name: str) -> Tuple[str, Optional[str]]:
    if section in _UNWIND:
        return "Unwind / Exception Tables", None
    plain = name.lstrip("_")
    if plain.startswith("lnv_shader_"):
        return "Built-in Shaders", ld._shader_fmt_from_name(plain)
    if section in ("__cstring", "__literal4", "__literal8", "__literal16", "__ustring", "__objc_methname"):
        return "Merged Strings / Constants Pool", None
    return ld.classify_object(section, _MEMBER_RE.sub(".a(", path))


def parse(text: str, file_bytes: Optional[int] = None, stripped_bytes: Optional[int] = None) -> Dict[str, object]:
    files: Dict[int, str] = {}
    sections: List[Tuple[int, int, str, str]] = []
    symbols: List[Tuple[int, int, int, str]] = []
    part = ""
    for line in text.splitlines():
        if line.startswith("#"):
            head = line[1:].strip()
            if head.endswith(":") and not head.startswith(("Path", "Arch")):
                part = head
            continue
        if part == "Object files:":
            m = _FILE_RE.match(line)
            if m:
                files[int(m.group(1))] = m.group(2)
        elif part == "Sections:":
            m = _SECTION_RE.match(line)
            if m:
                sections.append((int(m.group(1), 16), int(m.group(2), 16), m.group(3), m.group(4)))
        elif part == "Symbols:":
            m = _SYMBOL_RE.match(line)
            if m:
                symbols.append((int(m.group(1), 16), int(m.group(2), 16), int(m.group(3)), m.group(4)))
    if not sections or not symbols:
        raise ValueError("this is no map of Apple's linker: it has no sections or no symbols")

    empty = lambda: {"text": 0, "rdata": 0, "data": 0, "bss": 0, "other": 0}  # noqa: E731
    modules: Dict[str, Dict[str, int]] = {name: {**empty(), "text_plus_rdata": 0, "total_on_disk": 0} for name in ld.MODULE_ORDER}
    totals, fill, shaders = empty(), empty(), {}
    sections.sort()
    symbols.sort(key=lambda s: (s[0], s[1]))
    at = 0
    count = 0
    for start, size, segment, section in sections:
        kind = bucket(segment, section)
        totals[kind] += size
        end = start + size
        while at < len(symbols) and symbols[at][0] < start:
            at += 1
        used = 0
        reached = start
        while at < len(symbols) and symbols[at][0] < end:
            address, length, number, name = symbols[at]
            at += 1
            # Two names for the same bytes count once.
            first = max(address, reached)
            last = min(address + length, end)
            if last <= first:
                continue
            reached = last
            used += last - first
            count += 1
            module, fmt = owner(section, files.get(number, ""), name)
            modules[module][kind] += last - first
            if fmt is not None:
                shaders[fmt] = shaders.get(fmt, 0) + last - first
        if used > size:
            raise ValueError("%s,%s: more symbols than bytes (%d of %d)" % (segment, section, used, size))
        fill[kind] += size - used
    for kind in totals:
        if sum(m[kind] for m in modules.values()) + fill[kind] != totals[kind]:
            raise ValueError("%s does not add up" % kind)
    for m in modules.values():
        m["text_plus_rdata"] = m["text"] + m["rdata"]
        m["total_on_disk"] = m["text"] + m["rdata"] + m["data"] + m["other"]
    return {
        "source": "apple-ld-map",
        "attribution_version": ATTRIBUTION_VERSION,
        "file_bytes": file_bytes,
        "stripped_bytes": stripped_bytes,
        "entry_count": count,
        "section_totals": totals,
        "fill_by_bucket": fill,
        "shader_rdata_by_format": shaders,
        "modules": modules,
    }


def stripped_size(binary: pathlib.Path) -> int:
    with tempfile.TemporaryDirectory() as folder:
        out = pathlib.Path(folder) / "stripped"
        subprocess.run(["strip", "-x", "-o", str(out), str(binary)], check=True, capture_output=True)
        return out.stat().st_size


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--map", required=True)
    ap.add_argument("--binary", help="for the size of the file, and of the file after `strip -x`")
    ap.add_argument("--commit", default="unknown")
    ap.add_argument("--json-out", required=True)
    args = ap.parse_args(argv)
    sizes: Dict[str, int] = {}
    if args.binary:
        binary = pathlib.Path(args.binary)
        sizes = {"file_bytes": binary.stat().st_size, "stripped_bytes": stripped_size(binary)}
    found = parse(pathlib.Path(args.map).read_text(encoding="utf-8", errors="replace"), **sizes)
    out = pathlib.Path(args.json_out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps({"commit": args.commit, "date": datetime.date.today().isoformat(), **found}, indent=2) + "\n", encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
