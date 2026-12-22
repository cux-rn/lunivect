#!/usr/bin/env python3
"""Fail if a built SDL3-static archive or binary still contains `SDL3_DYNAMIC_API` (T5-PERF-03).

Guards the `LNV_SDL3_DYNAMIC_API=OFF` compile-definition path (`__RESHARPER__` in
`third_party/SDL3/src/dynapi/SDL_dynapi.h:60`): if an upstream SDL3 upgrade removes that
static-analyzer guard, this check fails loudly instead of silently re-enabling dynapi.

Usage: python tools/checks/check_sdl_no_dynapi.py <path-to-library-or-binary>
SPDX-License-Identifier: MIT
"""
import pathlib
import sys

NEEDLE = b"SDL3_DYNAMIC_API"


def main(argv):
    if len(argv) != 2:
        print(f"usage: {argv[0]} <artifact>", file=sys.stderr)
        return 2
    path = pathlib.Path(argv[1])
    if not path.is_file():
        print(f"check_sdl_no_dynapi: file not found: {path}", file=sys.stderr)
        return 1
    data = path.read_bytes()
    count = data.count(NEEDLE)
    if count:
        print(
            f"check_sdl_no_dynapi: FAIL: {path} contains {count} occurrence(s) of "
            f"{NEEDLE.decode('ascii')!r} (LNV_SDL3_DYNAMIC_API=OFF did not take effect; "
            f"check SDL_dynapi.h for the __RESHARPER__ guard)",
            file=sys.stderr,
        )
        return 1
    print(f"check_sdl_no_dynapi: OK: {path} (0 occurrences)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
