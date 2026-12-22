#!/usr/bin/env python3
"""Minimal pure-Python unified-diff applier for build-time third_party/patches/ (T5-PERF-03).

Avoids any dependency on external `patch` or `git` binaries across Windows/Linux/macOS/Android.
Usage:
  python tools/deps/apply_patch.py --patch FILE --in ORIG --out DEST
  python tools/deps/apply_patch.py --copy-dir SRC --dest-dir DST --patch FILE --target REL [--stamp FILE]
SPDX-License-Identifier: MIT
"""
import argparse
import hashlib
import pathlib
import re
import shutil
import sys

HUNK_RE = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")


def apply_unified_diff(orig_bytes, patch_text):
    """Apply a single-file unified diff to `orig_bytes` and return the patched bytes.
    Raises ValueError if any hunk context does not match verbatim."""
    lines = orig_bytes.splitlines(keepends=True)
    patch_lines = patch_text.replace("\r\n", "\n").splitlines(keepends=False)
    i = 0
    while i < len(patch_lines) and not patch_lines[i].startswith("@@ "):
        i += 1
    if i >= len(patch_lines):
        raise ValueError("patch contains no unified diff hunks")

    out = []
    pos = 0  # 0-based index into `lines`
    while i < len(patch_lines):
        line = patch_lines[i]
        m = HUNK_RE.match(line)
        if not m:
            raise ValueError(f"unexpected line outside hunk: {line!r}")
        old_start = int(m.group(1)) - 1
        old_count = int(m.group(2)) if m.group(2) is not None else 1
        if old_start < pos or old_start > len(lines):
            raise ValueError(f"hunk start {old_start + 1} out of range (pos={pos + 1}, len={len(lines)})")
        out.extend(lines[pos:old_start])
        pos = old_start
        i += 1

        consumed_old = 0
        while i < len(patch_lines) and not patch_lines[i].startswith("@@ "):
            pl = patch_lines[i]
            if pl.startswith("\\ No newline"):
                i += 1
                continue
            if not pl:
                tag, body = " ", ""
            else:
                tag, body = pl[0], pl[1:]
            if tag == " ":
                if pos >= len(lines):
                    raise ValueError(f"context past EOF at line {pos + 1}")
                cur = lines[pos].decode("utf-8")
                eol = "\r\n" if cur.endswith("\r\n") else ("\n" if cur.endswith("\n") else "")
                if (cur[:-len(eol)] if eol else cur) != body:
                    raise ValueError(f"context mismatch at line {pos + 1}: got {cur!r}, expected {body!r}")
                out.append(lines[pos])
                pos += 1
                consumed_old += 1
            elif tag == "-":
                if pos >= len(lines):
                    raise ValueError(f"removal past EOF at line {pos + 1}")
                cur = lines[pos].decode("utf-8")
                eol = "\r\n" if cur.endswith("\r\n") else ("\n" if cur.endswith("\n") else "")
                if (cur[:-len(eol)] if eol else cur) != body:
                    raise ValueError(f"removal mismatch at line {pos + 1}: got {cur!r}, expected {body!r}")
                pos += 1
                consumed_old += 1
            elif tag == "+":
                out.append((body + "\n").encode("utf-8"))
            else:
                raise ValueError(f"invalid hunk prefix {tag!r} in line {pl!r}")
            i += 1
        if consumed_old != old_count:
            raise ValueError(f"hunk old count mismatch: consumed {consumed_old}, header says {old_count}")

    out.extend(lines[pos:])
    return b"".join(out)


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def copy_and_patch(src_dir, dst_dir, patch_file, target_rel, stamp_file=None):
    src_dir = pathlib.Path(src_dir)
    dst_dir = pathlib.Path(dst_dir)
    patch_path = pathlib.Path(patch_file)
    patch_bytes = patch_path.read_bytes()
    orig_path = src_dir / target_rel
    orig_bytes = orig_path.read_bytes()
    patched = apply_unified_diff(orig_bytes, patch_bytes.decode("utf-8"))
    key = f"{sha256_bytes(patch_bytes)}:{sha256_bytes(orig_bytes)}\n"
    if stamp_file is not None:
        sp = pathlib.Path(stamp_file)
        if sp.is_file() and (dst_dir / target_rel).is_file() and sp.read_text(encoding="utf-8") == key:
            return
    if dst_dir.exists():
        shutil.rmtree(dst_dir)
    shutil.copytree(src_dir, dst_dir)
    target_dst = dst_dir / target_rel
    target_dst.write_bytes(patched)
    if stamp_file is not None:
        sp = pathlib.Path(stamp_file)
        sp.parent.mkdir(parents=True, exist_ok=True)
        sp.write_text(key, encoding="utf-8", newline="\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--patch", required=True)
    ap.add_argument("--copy-dir")
    ap.add_argument("--dest-dir")
    ap.add_argument("--target")
    ap.add_argument("--stamp")
    ap.add_argument("--in", dest="in_file")
    ap.add_argument("--out", dest="out_file")
    args = ap.parse_args()
    if args.copy_dir:
        if not args.dest_dir or not args.target:
            ap.error("--copy-dir requires --dest-dir and --target")
        copy_and_patch(args.copy_dir, args.dest_dir, args.patch, args.target, args.stamp)
    else:
        if not args.in_file or not args.out_file:
            ap.error("provide either --copy-dir or --in/--out")
        orig = pathlib.Path(args.in_file).read_bytes()
        patched = apply_unified_diff(orig, pathlib.Path(args.patch).read_text(encoding="utf-8"))
        out = pathlib.Path(args.out_file)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(patched)
    return 0


if __name__ == "__main__":
    sys.exit(main())
