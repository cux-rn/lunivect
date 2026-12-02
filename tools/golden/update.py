#!/usr/bin/env python3
"""Re-render the Golden references (task T1-GPU-05) and show what changed.

Usage: python tools/golden/update.py BUILD_DIR [scene-prefix ...]
Example: python tools/golden/update.py build/win-msvc-debug golden.d3d11.blend

References are rendered on the software rasterizer (WARP for D3D11), like CI. Rules
(docs/architecture/11-cross-platform.md §6): look at every changed image before committing,
attach the old and new images (or the -diff.png from the failing run) to the pull request,
and never update a reference to hide a difference between backends.
SPDX-License-Identifier: MIT
"""
import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    build = pathlib.Path(argv[0])
    exe = build / "tests" / ("lnv_golden_tests.exe" if sys.platform == "win32" else "lnv_golden_tests")
    if not exe.is_file():
        print(f"update: {exe} not found; build the tests first", file=sys.stderr)
        return 1
    env = dict(os.environ, LNV_GOLDEN_UPDATE="1")
    env.pop("LNV_GOLDEN_HARDWARE", None)
    res = subprocess.run([str(exe)] + (argv[1:] or ["golden."]), env=env)
    if res.returncode != 0:
        return res.returncode
    status = subprocess.run(["git", "status", "--short", "tests/golden/ref"], cwd=ROOT, capture_output=True, text=True)
    changed = status.stdout.strip()
    print("\nChanged references:\n" + (changed or "  (none)"))
    if changed:
        print("Review each image, then commit them with the reason in the message.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
