#!/usr/bin/env python3
"""Package Lunivect Android Prefab v2 AAR (arm64-v8a + x86_64; RFC-0025 §10.1 item 6).

Produces a deterministic Prefab v2 `.aar` archive containing:
  - AndroidManifest.xml, R.txt, classes.jar
  - jni/arm64-v8a/liblunivect.so, jni/x86_64/liblunivect.so
  - prefab/prefab.json, prefab/modules/lunivect/module.json
  - prefab/modules/lunivect/include/lunivect/**
  - prefab/modules/lunivect/libs/android.{arm64-v8a,x86_64}/{abi.json,liblunivect.so}
  - THIRD_PARTY_NOTICES.txt and META-INF/THIRD_PARTY_NOTICES.txt

Runs check_16k_alignment.py on both input .so files and on the final .aar.
Zero external dependencies (pure Python).
SPDX-License-Identifier: MIT
"""
import argparse
import io
import json
import pathlib
import sys
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_16k_alignment as chk  # noqa: E402

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
REQUIRED_ABIS = ("arm64-v8a", "x86_64")
FIXED_DATE_TIME = (2026, 1, 1, 0, 0, 0)


def _zip_info(name: str, is_exec: bool = False) -> zipfile.ZipInfo:
    zi = zipfile.ZipInfo(filename=name, date_time=FIXED_DATE_TIME)
    zi.compress_type = zipfile.ZIP_DEFLATED
    mode = 0o755 if is_exec else 0o644
    zi.external_attr = (0o100000 | mode) << 16
    return zi


def _empty_classes_jar() -> bytes:
    buf = io.BytesIO()
    manifest = b"Manifest-Version: 1.0\n\n"
    with zipfile.ZipFile(buf, "w") as jf:
        jf.writestr(_zip_info("META-INF/MANIFEST.MF"), manifest)
    return buf.getvalue()


def _android_manifest(package: str) -> bytes:
    xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        f'<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{package}" />\n'
    )
    return xml.encode("utf-8")


def _json_bytes(obj: object) -> bytes:
    return (json.dumps(obj, indent=2, sort_keys=True) + "\n").encode("utf-8")


def build_aar(
    *,
    arm64_so: pathlib.Path,
    x86_64_so: pathlib.Path,
    include_dir: pathlib.Path,
    notices_path: pathlib.Path,
    out_aar: pathlib.Path,
    version: str = "1.0.0",
    api_level: int = 26,
    ndk_major: int = 30,
    package: str = "org.lunivect.sdk",
    lib_name: str = "liblunivect",
) -> None:
    so_map = {
        "arm64-v8a": arm64_so,
        "x86_64": x86_64_so,
    }
    so_bytes: dict[str, bytes] = {}
    for abi, path in so_map.items():
        if not path.is_file():
            raise FileNotFoundError(f"missing {abi} shared library: {path}")
        raw = path.read_bytes()
        errs = chk.check_elf_bytes(raw, f"{abi}:{path}")
        if errs:
            raise ValueError("; ".join(errs))
        so_bytes[abi] = raw

    lnv_inc = include_dir / "lunivect"
    if not lnv_inc.is_dir():
        raise FileNotFoundError(f"missing public header directory: {lnv_inc}")
    headers = sorted(
        p for p in lnv_inc.rglob("*") if p.is_file() and p.suffix.lower() in (".h", ".hpp")
    )
    if not headers:
        raise ValueError(f"no headers found under {lnv_inc}")
    if not notices_path.is_file():
        raise FileNotFoundError(f"missing notices file: {notices_path}")
    notices_bytes = notices_path.read_bytes()

    out_aar.parent.mkdir(parents=True, exist_ok=True)
    so_filename = f"{lib_name}.so"
    prefab_json = {
        "schema_version": 2,
        "name": "lunivect",
        "version": version,
        "dependencies": [],
    }
    module_json = {
        "export_libraries": [],
        "library_name": lib_name,
    }

    with zipfile.ZipFile(out_aar, "w") as zf:
        zf.writestr(_zip_info("AndroidManifest.xml"), _android_manifest(package))
        zf.writestr(_zip_info("R.txt"), b"")
        zf.writestr(_zip_info("classes.jar"), _empty_classes_jar())
        zf.writestr(_zip_info("THIRD_PARTY_NOTICES.txt"), notices_bytes)
        zf.writestr(_zip_info("META-INF/THIRD_PARTY_NOTICES.txt"), notices_bytes)
        zf.writestr(_zip_info("prefab/prefab.json"), _json_bytes(prefab_json))
        zf.writestr(_zip_info("prefab/modules/lunivect/module.json"), _json_bytes(module_json))

        for hdr in headers:
            rel = hdr.relative_to(include_dir).as_posix()
            zf.writestr(_zip_info(f"prefab/modules/lunivect/include/{rel}"), hdr.read_bytes())

        for abi in REQUIRED_ABIS:
            raw = so_bytes[abi]
            # liblunivect.so exposes a pure C ABI and hides its internal libc++_static symbols,
            # so Prefab must advertise stl="none" (Prefab rejects shared + c++_static consumers).
            abi_json = {
                "abi": abi,
                "api": api_level,
                "ndk": ndk_major,
                "stl": "none",
                "static": False,
            }
            zf.writestr(_zip_info(f"jni/{abi}/{so_filename}", is_exec=True), raw)
            prefab_lib_dir = f"prefab/modules/lunivect/libs/android.{abi}"
            zf.writestr(_zip_info(f"{prefab_lib_dir}/abi.json"), _json_bytes(abi_json))
            zf.writestr(_zip_info(f"{prefab_lib_dir}/{so_filename}", is_exec=True), raw)

    _, aar_errs = chk.check_path(out_aar, REQUIRED_ABIS)
    if aar_errs:
        out_aar.unlink(missing_ok=True)
        raise ValueError("generated AAR failed 16 KB check: " + "; ".join(aar_errs))


def main() -> int:
    ap = argparse.ArgumentParser(description="Build deterministic Lunivect Prefab v2 AAR.")
    ap.add_argument("--arm64-so", required=True, type=pathlib.Path)
    ap.add_argument("--x86-64-so", required=True, type=pathlib.Path)
    ap.add_argument("--include-dir", default=REPO_ROOT / "include", type=pathlib.Path)
    ap.add_argument("--notices", default=REPO_ROOT / "THIRD_PARTY_NOTICES.txt", type=pathlib.Path)
    ap.add_argument("--version", default="1.0.0")
    ap.add_argument("--api", default=26, type=int)
    ap.add_argument("--ndk", default=30, type=int)
    ap.add_argument("--package", default="org.lunivect.sdk")
    ap.add_argument("--out", required=True, type=pathlib.Path)
    args = ap.parse_args()

    build_aar(
        arm64_so=args.arm64_so,
        x86_64_so=args.x86_64_so,
        include_dir=args.include_dir,
        notices_path=args.notices,
        out_aar=args.out,
        version=args.version,
        api_level=args.api,
        ndk_major=args.ndk,
        package=args.package,
    )
    print(f"PASS: packaged Prefab v2 AAR -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
