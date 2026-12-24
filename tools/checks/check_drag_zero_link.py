#!/usr/bin/env python3
"""A program that does not turn on drag and drop does not contain its code (RFC-0040 §12, T5-REF-01).

Reads the link maps of MSVC and lld-link (/MAP), GNU ld and lld (-Wl,-Map) and Apple's linkers (-Wl,-map) and looks for
the names of ui_drag.c, ui_drop.c and ui_drag_draw.c, which all begin with lnv_uidrag_, and for the reader of file lists.
CTest runs it over programs built with optimisation; with --expect-present over one that does use drag and drop.

SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import sys

DRAG = re.compile(r"(?<![A-Za-z0-9_])_?(lnv_uidrag_\w+|lnv_transfer_decode_uri_list_)")
UI = re.compile(r"(?<![A-Za-z0-9_])_?lnv_ui_create(?![A-Za-z0-9_])")


def linked_part(text):
    """The map without what the linker has thrown away: GNU ld and Apple's ld list that too."""
    at = text.find("Linker script and memory map")
    if at >= 0:
        text = text[at:]
    at = text.find("# Dead Stripped Symbols:")
    return text[:at] if at >= 0 else text


def check(text, expect_present):
    part = linked_part(text)
    if not UI.search(part):
        return ["lnv_ui_create is not in the map: this is not the map of a program with a UI"]
    names = sorted(set(DRAG.findall(part)))
    if expect_present:
        return [] if names else ["no name of drag and drop is in the map of a program that uses it"]
    if names:
        more = "" if len(names) <= 5 else f" and {len(names) - 5} more"
        return [f"drag and drop is linked into a program that does not turn it on: {', '.join(names[:5])}{more}"]
    return []


def main(argv=None):
    ap = argparse.ArgumentParser(description="Check that drag and drop is only linked into programs that use it")
    ap.add_argument("map", type=pathlib.Path)
    ap.add_argument("--expect-present", action="store_true")
    args = ap.parse_args(argv)
    try:
        text = args.map.read_text(encoding="utf-8", errors="replace")
    except OSError as e:
        print(f"check_drag_zero_link: {e}", file=sys.stderr)
        return 1
    errors = check(text, args.expect_present)
    for e in errors:
        print(f"{args.map}: {e}", file=sys.stderr)
    if not errors:
        print(f"check_drag_zero_link OK: {args.map.name}")
    return 1 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main())
