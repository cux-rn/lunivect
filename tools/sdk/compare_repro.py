#!/usr/bin/env python3
"""Compare two SDK release archives built independently from the same commit (TR-DIST-01).

Compares archive bytes directly and, when they differ, inspects every member inside both
archives (zip or tar.gz) byte-for-byte, reporting exact differing members, byte offsets,
and diagnosed root causes (PE/COFF timestamps, CodeView GUID/PDB, ar header timestamps,
Mach-O LC_UUID, ELF build-id, or cascading SHA256SUMS.txt).

SPDX-License-Identifier: MIT
"""
import argparse
import hashlib
import json
import pathlib
import struct
import sys
import tarfile
import zipfile


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read_archive_members(archive_path: pathlib.Path) -> dict[str, bytes]:
    members: dict[str, bytes] = {}
    name = archive_path.name.lower()
    if name.endswith(".zip"):
        with zipfile.ZipFile(archive_path, "r") as zf:
            for zi in zf.infolist():
                if zi.is_dir():
                    continue
                parts = zi.filename.split("/", 1)
                rel = parts[1] if len(parts) == 2 else zi.filename
                members[rel] = zf.read(zi)
    elif name.endswith(".tar.gz") or name.endswith(".tgz"):
        with tarfile.open(archive_path, "r:gz") as tf:
            for ti in tf.getmembers():
                if ti.isdir():
                    continue
                parts = ti.name.split("/", 1)
                rel = parts[1] if len(parts) == 2 else ti.name
                if ti.issym():
                    members[rel] = ("symlink:" + ti.linkname).encode("utf-8")
                elif ti.isfile():
                    fobj = tf.extractfile(ti)
                    members[rel] = fobj.read() if fobj is not None else b""
    else:
        raise ValueError(f"unsupported archive format: {archive_path.name}")
    return members


def first_diff_offset(a: bytes, b: bytes) -> int:
    n = min(len(a), len(b))
    for i in range(n):
        if a[i] != b[i]:
            return i
    return n if len(a) != len(b) else -1


def count_diff_bytes(a: bytes, b: bytes) -> int:
    n = min(len(a), len(b))
    diffs = abs(len(a) - len(b))
    for i in range(n):
        if a[i] != b[i]:
            diffs += 1
    return diffs


def diagnose_diff(rel: str, a: bytes, b: bytes, first_off: int) -> str:
    if rel == "SHA256SUMS.txt":
        return "cascades from differing binary members listed in SHA256SUMS.txt"
    reasons = []
    # Unix / MSVC static archive `!<arch>\n`
    if a.startswith(b"!<arch>\n") and b.startswith(b"!<arch>\n"):
        if first_off < 68 and 16 <= first_off < 40:
            reasons.append("ar member header mtime/timestamp")
        else:
            reasons.append("embedded object file metadata (COFF/ELF/Mach-O timestamp or section bytes)")
    # PE/COFF image (`MZ` ... `PE\0\0`)
    if len(a) >= 0x40 and len(b) >= 0x40 and a[:2] == b"MZ" and b[:2] == b"MZ":
        pe_off = struct.unpack_from("<I", a, 0x3C)[0]
        if pe_off + 24 <= min(len(a), len(b)) and a[pe_off:pe_off + 4] == b"PE\x00\x00":
            if a[pe_off + 8:pe_off + 12] != b[pe_off + 8:pe_off + 12]:
                reasons.append("PE COFF header TimeDateStamp (without /Brepro)")
            rsds_a = a.find(b"RSDS")
            rsds_b = b.find(b"RSDS")
            if rsds_a >= 0 and rsds_a == rsds_b and a[rsds_a:rsds_a + 24] != b[rsds_b:rsds_b + 24]:
                reasons.append("PE CodeView RSDS GUID/age")
    # Mach-O (64-bit LE/BE or fat)
    if len(a) >= 32 and len(b) >= 32:
        magic = struct.unpack_from("<I", a, 0)[0]
        if magic in (0xFEEDFACF, 0xFEEDFACE, 0xCAFEBABE, 0xBEBAFECA):
            # Scan load commands for LC_UUID (0x1B) or LC_CODE_SIGNATURE (0x1D)
            if magic == 0xFEEDFACF:
                ncmds = struct.unpack_from("<I", a, 16)[0]
                off = 32
                for _ in range(min(ncmds, 256)):
                    if off + 8 > min(len(a), len(b)):
                        break
                    cmd, cmdsize = struct.unpack_from("<II", a, off)
                    if cmdsize < 8 or off + cmdsize > min(len(a), len(b)):
                        break
                    if cmd == 0x1B and a[off:off + cmdsize] != b[off:off + cmdsize]:
                        reasons.append("Mach-O LC_UUID")
                    if cmd == 0x1D and a[off:off + cmdsize] != b[off:off + cmdsize]:
                        reasons.append("Mach-O LC_CODE_SIGNATURE")
                    off += cmdsize
    # ELF
    if a.startswith(b"\x7fELF") and b.startswith(b"\x7fELF"):
        if b"GNU\x00" in a[:4096]:
            reasons.append("ELF section/note bytes (e.g. build-id or timestamp)")
        else:
            reasons.append("ELF binary bytes differ")
    if not reasons:
        if rel.endswith((".txt", ".json", ".cmake", ".pc", ".h", ".c", ".md")):
            reasons.append(f"text differs at byte {first_off}")
        else:
            reasons.append(f"binary differs at byte {first_off}")
    return "; ".join(dict.fromkeys(reasons))


def compare_archives(arc_a: pathlib.Path, arc_b: pathlib.Path, label: str) -> dict:
    raw_a = arc_a.read_bytes()
    raw_b = arc_b.read_bytes()
    sha_a = sha256_bytes(raw_a)
    sha_b = sha256_bytes(raw_b)
    identical_archive = raw_a == raw_b

    mem_a = read_archive_members(arc_a)
    mem_b = read_archive_members(arc_b)
    all_keys = sorted(set(mem_a) | set(mem_b))
    only_a = sorted(set(mem_a) - set(mem_b))
    only_b = sorted(set(mem_b) - set(mem_a))
    diffs = []
    identical_members = 0

    for k in all_keys:
        if k not in mem_a or k not in mem_b:
            continue
        ba, bb = mem_a[k], mem_b[k]
        if ba == bb:
            identical_members += 1
            continue
        off = first_diff_offset(ba, bb)
        diffs.append({
            "path": k,
            "size_a": len(ba),
            "size_b": len(bb),
            "sha256_a": sha256_bytes(ba),
            "sha256_b": sha256_bytes(bb),
            "first_diff_offset": off,
            "diff_bytes": count_diff_bytes(ba, bb),
            "reason": diagnose_diff(k, ba, bb, off),
        })

    return {
        "label": label,
        "archive_a": arc_a.name,
        "archive_b": arc_b.name,
        "size_a": len(raw_a),
        "size_b": len(raw_b),
        "sha256_a": sha_a,
        "sha256_b": sha_b,
        "identical_archive": identical_archive,
        "total_members": len(all_keys),
        "identical_members": identical_members,
        "only_in_a": only_a,
        "only_in_b": only_b,
        "differing_members": diffs,
    }


def render_markdown(rep: dict) -> str:
    verdict = "IDENTICAL (byte-for-byte)" if rep["identical_archive"] else (
        f"DIFFERS ({len(rep['differing_members'])}/{rep['total_members']} members)"
    )
    lines = [
        f"### Reproducibility check: `{rep['label']}`",
        "",
        f"- **Result**: **{verdict}**",
        f"- **Build 1**: `{rep['archive_a']}` ({rep['size_a']:,} bytes, `sha256:{rep['sha256_a'][:16]}...`)",
        f"- **Build 2**: `{rep['archive_b']}` ({rep['size_b']:,} bytes, `sha256:{rep['sha256_b'][:16]}...`)",
        f"- **Identical members**: `{rep['identical_members']} / {rep['total_members']}`",
    ]
    if rep["only_in_a"]:
        lines.append(f"- **Only in Build 1**: {', '.join(rep['only_in_a'][:10])}")
    if rep["only_in_b"]:
        lines.append(f"- **Only in Build 2**: {', '.join(rep['only_in_b'][:10])}")
    if rep["differing_members"]:
        lines.extend([
            "",
            "| Member | Size A | Size B | First Diff Offset | Diff Bytes | Diagnosed Cause |",
            "|---|---:|---:|---:|---:|---|",
        ])
        for d in rep["differing_members"]:
            lines.append(
                f"| `{d['path']}` | {d['size_a']:,} | {d['size_b']:,} | {d['first_diff_offset']} "
                f"| {d['diff_bytes']:,} | {d['reason']} |"
            )
    lines.append("")
    return "\n".join(lines)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("archive_a", type=pathlib.Path)
    ap.add_argument("archive_b", type=pathlib.Path)
    ap.add_argument("--label", default="sdk")
    ap.add_argument("--md-out", type=pathlib.Path, default=None)
    ap.add_argument("--json-out", type=pathlib.Path, default=None)
    ap.add_argument("--strict", action="store_true", help="exit 1 if archives differ")
    args = ap.parse_args(argv)

    rep = compare_archives(args.archive_a, args.archive_b, args.label)
    md = render_markdown(rep)
    print(md)
    if args.md_out is not None:
        args.md_out.parent.mkdir(parents=True, exist_ok=True)
        args.md_out.write_bytes(md.encode("utf-8"))
    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_bytes((json.dumps(rep, indent=2) + "\n").encode("utf-8"))
    if args.strict and not rep["identical_archive"]:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
