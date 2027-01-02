#!/usr/bin/env python3
"""Package Lunivect Android Prefab v2 AAR (arm64-v8a + x86_64; RFC-0025 §10.1 item 6).

    cmake --preset android-package-arm64 && cmake --build --preset android-package-arm64
    cmake --preset android-package-x86_64 && cmake --build --preset android-package-x86_64
    python tools/android/package_aar.py --arm64 build/android-package-arm64 --x86-64 build/android-package-x86_64 --out dist/lunivect.aar

Produces a deterministic Prefab v2 `.aar` archive containing:
  - AndroidManifest.xml (package org.lunivect.sdk, no <activity> declaration)
  - R.txt
  - proguard.txt (what R8 may not take out or rename in a program that uses this)
  - classes.jar (compiled GameActivity, GameTextInput*, and org.lunivect.*; bytecode <= Java 11)
  - jni/arm64-v8a/liblunivect.so, jni/x86_64/liblunivect.so
  - prefab/prefab.json,
    prefab/modules/lunivect/{module.json, include/lunivect/**,
                             libs/android.{arm64-v8a,x86_64}/{abi.json, liblunivect.so}}
  - prefab/modules/lunivect_android_entry/{module.json,
                             libs/android.{arm64-v8a,x86_64}/{abi.json, liblunivect_android_entry.a}}
  - THIRD_PARTY_NOTICES.txt and META-INF/THIRD_PARTY_NOTICES.txt

Runs check_16k_alignment.py on both input .so files and on the final .aar.
Zero external Python dependencies (uses JDK javac and NDK llvm-ar for Java / static archive steps).
SPDX-License-Identifier: MIT
"""
import argparse
import io
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_16k_alignment as chk  # noqa: E402

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
REQUIRED_ABIS = ("arm64-v8a", "x86_64")
FIXED_DATE_TIME = (2026, 1, 1, 0, 0, 0)
MAX_JAVA_CLASS_MAJOR = 55  # Java 11

DEFAULT_ANDROIDX_ARTIFACTS = (
    ("androidx.appcompat", "appcompat", "1.6.1", "aar"),
    ("androidx.appcompat", "appcompat-resources", "1.6.1", "aar"),
    ("androidx.core", "core", "1.9.0", "aar"),
    ("androidx.annotation", "annotation", "1.3.0", "jar"),
    ("androidx.annotation", "annotation-experimental", "1.3.0", "aar"),
    ("androidx.activity", "activity", "1.6.0", "aar"),
    ("androidx.fragment", "fragment", "1.3.6", "aar"),
    ("androidx.lifecycle", "lifecycle-common", "2.5.1", "jar"),
    ("androidx.lifecycle", "lifecycle-viewmodel", "2.5.1", "aar"),
    ("androidx.lifecycle", "lifecycle-livedata-core", "2.5.1", "aar"),
    ("androidx.arch.core", "core-common", "2.1.0", "jar"),
    ("androidx.savedstate", "savedstate", "1.2.0", "aar"),
    ("androidx.drawerlayout", "drawerlayout", "1.0.0", "aar"),
    ("org.jetbrains.kotlin", "kotlin-stdlib", "1.9.0", "jar"),
)


def _zip_info(name: str, is_exec: bool = False) -> zipfile.ZipInfo:
    zi = zipfile.ZipInfo(filename=name, date_time=FIXED_DATE_TIME)
    zi.compress_type = zipfile.ZIP_DEFLATED
    mode = 0o755 if is_exec else 0o644
    zi.external_attr = (0o100000 | mode) << 16
    return zi


def _android_manifest(package: str) -> bytes:
    xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        f'<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{package}">\n'
        "    <application>\n"
        "        <!-- Pictures that the program copies: the clipboard only holds their address. -->\n"
        '        <provider android:name="org.lunivect.platform.LnvClipProvider" android:authorities="${applicationId}.lunivect.clip"\n'
        '            android:exported="false" android:grantUriPermissions="true" />\n'
        "    </application>\n"
        "</manifest>\n"
    )
    return xml.encode("utf-8")


# Native code finds these by their names, which R8 does not see: without the rules a program that is made smaller is silent on headphones, on
# the lock screen and for a screen reader, or does not start.
CONSUMER_RULES = (
    "-keep class org.lunivect.** { *; }\n"
    "-keep class com.google.androidgamesdk.** { *; }\n"
    "-keep class androidx.core.graphics.Insets { *; }\n"
    "-keep class androidx.core.view.WindowInsetsCompat$Type { *; }\n"
    "-dontwarn com.google.androidgamesdk.**\n"
)


def _json_bytes(obj: object) -> bytes:
    return (json.dumps(obj, indent=2, sort_keys=True) + "\n").encode("utf-8")


# GameActivity.h and what it needs: with it a program reaches its own Activity (examples/android-app/permission).
AGDK_HEADERS = {
    "common/gamesdk_common.h": "include",
    "game-activity/GameActivity.h": "game-activity/prefab-src/modules/game-activity/include",
    "game-activity/GameActivityEvents.h": "game-activity/prefab-src/modules/game-activity/include",
    "game-text-input/gametextinput.h": "game-text-input/prefab-src/modules/game-text-input/include",
}


def agdk_headers(repo_root: pathlib.Path) -> dict[str, pathlib.Path]:
    """Name in #include <...> -> file."""
    return {name: repo_root / "third_party" / "agdk" / folder / name for name, folder in AGDK_HEADERS.items()}


def default_java_sources(repo_root: pathlib.Path) -> list[pathlib.Path]:
    game_activity = (
        repo_root
        / "third_party/agdk/game-activity/src/main/java/com/google/androidgamesdk/GameActivity.java"
    )
    gti_dir = (
        repo_root
        / "third_party/agdk/game-text-input/src/main/java/com/google/androidgamesdk/gametextinput"
    )
    sources = [game_activity]
    if gti_dir.is_dir():
        sources.extend(sorted(gti_dir.glob("*.java")))
    sources.extend(sorted((repo_root / "src/platform/android/java").rglob("*.java")))
    for src in sources:
        if not src.is_file():
            raise FileNotFoundError(f"missing Android Java source: {src}")
    return sources


def find_javac(explicit: pathlib.Path | None = None) -> pathlib.Path:
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"javac not found: {explicit}")
        return explicit
    exe = "javac.exe" if os.name == "nt" else "javac"
    candidates: list[pathlib.Path] = []
    java_home = os.environ.get("JAVA_HOME")
    if java_home:
        candidates.append(pathlib.Path(java_home) / "bin" / exe)
    if os.name == "nt":
        candidates.append(pathlib.Path("C:/Program Files/Android/Android Studio/jbr/bin/javac.exe"))
    found = shutil.which("javac")
    if found:
        candidates.append(pathlib.Path(found))
    for cand in candidates:
        if cand.is_file():
            return cand
    raise FileNotFoundError("unable to locate javac (set JAVA_HOME or pass --javac)")


def find_android_jar(explicit: pathlib.Path | None = None) -> pathlib.Path:
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"android.jar not found: {explicit}")
        return explicit
    for env_key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        root = os.environ.get(env_key)
        if not root:
            continue
        platforms = pathlib.Path(root) / "platforms"
        if not platforms.is_dir():
            continue
        pref = platforms / "android-34" / "android.jar"
        if pref.is_file():
            return pref
        jars = sorted(platforms.glob("android-*/android.jar"))
        if jars:
            return jars[-1]
    raise FileNotFoundError("unable to locate android.jar (set ANDROID_HOME or pass --android-jar)")


def discover_cached_androidx_classpath() -> list[pathlib.Path]:
    gradle_home = pathlib.Path(os.environ.get("GRADLE_USER_HOME") or (pathlib.Path.home() / ".gradle"))
    base = gradle_home / "caches" / "modules-2" / "files-2.1"
    if not base.is_dir():
        raise FileNotFoundError(
            f"Gradle offline cache not found at {base}; pass --java-classpath explicitly"
        )
    out: list[pathlib.Path] = []
    for group, artifact, version, ext in DEFAULT_ANDROIDX_ARTIFACTS:
        vdir = base / group / artifact / version
        if not vdir.is_dir():
            raise FileNotFoundError(
                f"missing cached dependency {group}:{artifact}:{version} ({ext}) under {vdir}; "
                "pass --java-classpath explicitly"
            )
        hits = sorted(vdir.rglob(f"{artifact}-{version}.{ext}"))
        if not hits:
            raise FileNotFoundError(
                f"missing {artifact}-{version}.{ext} under {vdir}; pass --java-classpath explicitly"
            )
        out.append(hits[0])
    return out


def find_llvm_ar(explicit: pathlib.Path | None = None) -> pathlib.Path:
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"llvm-ar not found: {explicit}")
        return explicit
    exe = "llvm-ar.exe" if os.name == "nt" else "llvm-ar"
    ndk = os.environ.get("ANDROID_NDK_HOME") or os.environ.get("ANDROID_NDK_ROOT")
    if ndk:
        ndk_root = pathlib.Path(ndk)
        for host in ("windows-x86_64", "linux-x86_64", "darwin-x86_64", "darwin-arm64"):
            cand = ndk_root / "toolchains/llvm/prebuilt" / host / "bin" / exe
            if cand.is_file():
                return cand
    for tool in ("llvm-ar", "ar"):
        found = shutil.which(tool)
        if found:
            return pathlib.Path(found)
    raise FileNotFoundError("unable to locate llvm-ar (set ANDROID_NDK_HOME or pass --llvm-ar)")


def check_class_bytes(raw: bytes, label: str, max_major: int = MAX_JAVA_CLASS_MAJOR) -> None:
    if len(raw) < 8:
        raise ValueError(f"invalid Java class (truncated): {label}")
    magic, _minor, major = struct.unpack_from(">IHH", raw, 0)
    if magic != 0xCAFEBABE:
        raise ValueError(f"invalid Java class magic 0x{magic:08x}: {label}")
    if major > max_major:
        raise ValueError(
            f"Java class bytecode version {major} exceeds max {max_major} (Java 11): {label}"
        )


def quiet_java(text: str) -> str:
    """`text` without its Log.d and Log.v. InputConnection of the AGDK writes what is typed with every one of them, a password too, and
    in release builds as well (KI-2287). Lines stay where they are; agdk_java.gradle does the same for the programs in this repository."""
    out: list[str] = []
    at = 0
    for m in re.finditer(r"\bLog\.[dv]\(", text):
        if m.start() < at:
            continue
        i, depth, inside = m.end(), 1, ""
        while depth > 0:
            c = text[i]
            i += 1
            if inside:
                if c == "\\":
                    i += 1
                elif c == inside:
                    inside = ""
            elif c in "\"'":
                inside = c
            elif c == "(":
                depth += 1
            elif c == ")":
                depth -= 1
        out.append(text[at : m.start()])  # the ";" stays: it can be all that an if has
        out.append("\n" * text.count("\n", m.start(), i))
        at = i
    out.append(text[at:])
    return "".join(out)


def quiet_sources(sources: list[pathlib.Path], into: pathlib.Path) -> list[pathlib.Path]:
    """Those of the AGDK as copies in `into`, without their debug messages; the others as they are."""
    out: list[pathlib.Path] = []
    for n, s in enumerate(sources):
        if "com/google/androidgamesdk/" not in s.as_posix():
            out.append(s)
            continue
        to = into / f"{n:03d}" / s.name
        to.parent.mkdir(parents=True)
        to.write_bytes(quiet_java(s.read_text(encoding="utf-8")).encode("utf-8"))
        out.append(to)
    return out


def compile_classes_jar(
    *,
    sources: list[pathlib.Path],
    android_jar: pathlib.Path,
    classpath_items: list[pathlib.Path],
    javac: pathlib.Path,
) -> bytes:
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        cp_jars: list[str] = [str(android_jar)]
        aar_idx = 0
        for item in classpath_items:
            if not item.is_file():
                raise FileNotFoundError(f"missing Java classpath item: {item}")
            if item.suffix.lower() == ".aar":
                with zipfile.ZipFile(item) as azf:
                    if "classes.jar" not in azf.namelist():
                        raise ValueError(f"AAR has no classes.jar: {item}")
                    out_jar = tmp / f"dep_{aar_idx:02d}.jar"
                    out_jar.write_bytes(azf.read("classes.jar"))
                    cp_jars.append(str(out_jar))
                    aar_idx += 1
            else:
                cp_jars.append(str(item))

        classes_dir = tmp / "classes"
        classes_dir.mkdir()
        cmd = [
            str(javac),
            "-source",
            "11",
            "-target",
            "11",
            "-encoding",
            "UTF-8",
            "-Xlint:-options",
            "-classpath",
            os.pathsep.join(cp_jars),
            "-d",
            str(classes_dir),
            *[str(s) for s in quiet_sources(sources, tmp / "agdk")],
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(
                f"javac failed ({res.returncode}):\n{res.stdout}\n{res.stderr}"
            )

        class_files = sorted(classes_dir.rglob("*.class"))
        if not class_files:
            raise RuntimeError("javac produced no .class files")

        buf = io.BytesIO()
        manifest = b"Manifest-Version: 1.0\n\n"
        with zipfile.ZipFile(buf, "w") as jf:
            jf.writestr(_zip_info("META-INF/MANIFEST.MF"), manifest)
            for cf in class_files:
                raw = cf.read_bytes()
                rel = cf.relative_to(classes_dir).as_posix()
                check_class_bytes(raw, rel)
                jf.writestr(_zip_info(rel), raw)
        return buf.getvalue()


def merge_static_archives_deterministic(
    archives: list[pathlib.Path],
    llvm_ar: pathlib.Path,
) -> bytes:
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        seen_names: set[str] = set()
        objs: list[pathlib.Path] = []
        for idx, arc in enumerate(archives):
            if not arc.is_file():
                raise FileNotFoundError(f"missing static archive: {arc}")
            arc_abs = arc.resolve()
            sub = tmp / f"in_{idx}"
            sub.mkdir()
            res = subprocess.run(
                [str(llvm_ar), "x", str(arc_abs)],
                cwd=str(sub),
                capture_output=True,
                text=True,
            )
            if res.returncode != 0:
                raise RuntimeError(f"llvm-ar x failed for {arc}: {res.stderr}")
            members = sorted(p for p in sub.iterdir() if p.is_file())
            if not members:
                raise ValueError(f"static archive has no object members: {arc}")
            for m in members:
                if m.name in seen_names:
                    raise ValueError(f"duplicate archive member name {m.name} while merging {arc}")
                seen_names.add(m.name)
                objs.append(m)

        objs.sort(key=lambda p: p.name)
        out_a = tmp / "merged.a"
        res = subprocess.run(
            [str(llvm_ar), "rcsD", str(out_a), *[str(p) for p in objs]],
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            raise RuntimeError(f"llvm-ar rcsD failed: {res.stderr}")
        return out_a.read_bytes()


def build_aar(
    *,
    arm64_so: pathlib.Path,
    x86_64_so: pathlib.Path,
    arm64_entry_a: pathlib.Path,
    x86_64_entry_a: pathlib.Path,
    classes_jar_bytes: bytes,
    include_dir: pathlib.Path,
    entry_headers: dict[str, pathlib.Path],
    notices_path: pathlib.Path,
    out_aar: pathlib.Path,
    arm64_agdk_a: pathlib.Path | None = None,
    x86_64_agdk_a: pathlib.Path | None = None,
    llvm_ar: pathlib.Path | None = None,
    entry_stl: str = "c++_static",
    version: str = "1.0.0",
    api_level: int = 26,
    ndk_major: int = 30,
    package: str = "org.lunivect.sdk",
    lib_name: str = "liblunivect",
    entry_lib_name: str = "liblunivect_android_entry",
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

    entry_map = {
        "arm64-v8a": (arm64_entry_a, arm64_agdk_a),
        "x86_64": (x86_64_entry_a, x86_64_agdk_a),
    }
    entry_bytes: dict[str, bytes] = {}
    ar_tool: pathlib.Path | None = None
    for abi, (entry_a, agdk_a) in entry_map.items():
        if not entry_a.is_file():
            raise FileNotFoundError(f"missing {abi} android entry archive: {entry_a}")
        if agdk_a is not None:
            if ar_tool is None:
                ar_tool = find_llvm_ar(llvm_ar)
            entry_bytes[abi] = merge_static_archives_deterministic([entry_a, agdk_a], ar_tool)
        else:
            entry_bytes[abi] = entry_a.read_bytes()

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
    entry_filename = f"{entry_lib_name}.a"
    prefab_json = {
        "schema_version": 2,
        "name": "lunivect",
        "version": version,
        "dependencies": [],
    }
    core_module_json = {
        "export_libraries": [],
        "library_name": lib_name,
    }
    entry_module_json = {
        "export_libraries": [":lunivect", "-landroid", "-llog"],
        "library_name": entry_lib_name,
    }

    with zipfile.ZipFile(out_aar, "w") as zf:
        zf.writestr(_zip_info("AndroidManifest.xml"), _android_manifest(package))
        zf.writestr(_zip_info("R.txt"), b"")
        zf.writestr(_zip_info("proguard.txt"), CONSUMER_RULES.encode("utf-8"))
        zf.writestr(_zip_info("classes.jar"), classes_jar_bytes)
        zf.writestr(_zip_info("THIRD_PARTY_NOTICES.txt"), notices_bytes)
        zf.writestr(_zip_info("META-INF/THIRD_PARTY_NOTICES.txt"), notices_bytes)
        zf.writestr(_zip_info("prefab/prefab.json"), _json_bytes(prefab_json))
        zf.writestr(_zip_info("prefab/modules/lunivect/module.json"), _json_bytes(core_module_json))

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

        zf.writestr(
            _zip_info("prefab/modules/lunivect_android_entry/module.json"),
            _json_bytes(entry_module_json),
        )
        for name, path in sorted(entry_headers.items()):
            zf.writestr(_zip_info(f"prefab/modules/lunivect_android_entry/include/{name}"), path.read_bytes())
        for abi in REQUIRED_ABIS:
            entry_abi_json = {
                "abi": abi,
                "api": api_level,
                "ndk": ndk_major,
                "stl": entry_stl,
                "static": True,
            }
            prefab_entry_dir = f"prefab/modules/lunivect_android_entry/libs/android.{abi}"
            zf.writestr(_zip_info(f"{prefab_entry_dir}/abi.json"), _json_bytes(entry_abi_json))
            zf.writestr(_zip_info(f"{prefab_entry_dir}/{entry_filename}"), entry_bytes[abi])

    _, aar_errs = chk.check_path(out_aar, REQUIRED_ABIS)
    if aar_errs:
        out_aar.unlink(missing_ok=True)
        raise ValueError("generated AAR failed 16 KB check: " + "; ".join(aar_errs))


def project_version(repo_root: pathlib.Path) -> str:
    found = re.search(r"project\(\s*[Ll]univect\s+VERSION\s+([0-9.]+)", (repo_root / "CMakeLists.txt").read_text(encoding="utf-8"))
    if not found:
        raise ValueError("CMakeLists.txt tells no version")
    return found.group(1)


def of_build(folder: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path, pathlib.Path]:
    """The shared library, the entry and the AGDK in a build folder of one of the presets android-package-*."""
    out = (folder / "liblunivect.so", folder / "src/platform/liblunivect_android_entry.a", folder / "third_party/liblnv_agdk.a")
    for path in out:
        if not path.is_file():
            raise FileNotFoundError(f"{path} is not there: build the presets android-package-arm64 and android-package-x86_64 first")
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="Build deterministic Lunivect Prefab v2 AAR.")
    ap.add_argument("--arm64", type=pathlib.Path, help="build folder of the preset android-package-arm64")
    ap.add_argument("--x86-64", type=pathlib.Path, help="build folder of the preset android-package-x86_64")
    ap.add_argument("--arm64-so", type=pathlib.Path)
    ap.add_argument("--x86-64-so", type=pathlib.Path)
    ap.add_argument("--arm64-entry-a", type=pathlib.Path)
    ap.add_argument("--x86-64-entry-a", type=pathlib.Path)
    ap.add_argument("--arm64-agdk-a", type=pathlib.Path)
    ap.add_argument("--x86-64-agdk-a", type=pathlib.Path)
    ap.add_argument("--llvm-ar", type=pathlib.Path)
    ap.add_argument("--entry-stl", default="c++_static")
    ap.add_argument("--repo-root", default=REPO_ROOT, type=pathlib.Path)
    ap.add_argument("--include-dir", type=pathlib.Path)
    ap.add_argument("--notices", type=pathlib.Path)
    ap.add_argument("--android-jar", type=pathlib.Path)
    ap.add_argument("--javac", type=pathlib.Path)
    ap.add_argument("--java-classpath", action="append", default=[])
    ap.add_argument("--classes-jar", type=pathlib.Path)
    ap.add_argument("--version", help="the version in CMakeLists.txt if it is not said")
    ap.add_argument("--api", default=26, type=int)
    ap.add_argument("--ndk", default=30, type=int)
    ap.add_argument("--package", default="org.lunivect.sdk")
    ap.add_argument("--out", required=True, type=pathlib.Path)
    args = ap.parse_args()
    if args.arm64 is not None:
        args.arm64_so, args.arm64_entry_a, args.arm64_agdk_a = of_build(args.arm64)
    if args.x86_64 is not None:
        args.x86_64_so, args.x86_64_entry_a, args.x86_64_agdk_a = of_build(args.x86_64)
    if None in (args.arm64_so, args.x86_64_so, args.arm64_entry_a, args.x86_64_entry_a):
        ap.error("--arm64 and --x86-64 are needed")

    include_dir = args.include_dir or (args.repo_root / "include")
    notices = args.notices or (args.repo_root / "THIRD_PARTY_NOTICES.txt")

    if args.classes_jar is not None:
        classes_jar_bytes = args.classes_jar.read_bytes()
    else:
        javac = find_javac(args.javac)
        android_jar = find_android_jar(args.android_jar)
        if args.java_classpath:
            cp_items: list[pathlib.Path] = []
            for raw_cp in args.java_classpath:
                for part in raw_cp.split(os.pathsep):
                    if part:
                        cp_items.append(pathlib.Path(part))
        else:
            cp_items = discover_cached_androidx_classpath()
        sources = default_java_sources(args.repo_root)
        classes_jar_bytes = compile_classes_jar(
            sources=sources,
            android_jar=android_jar,
            classpath_items=cp_items,
            javac=javac,
        )

    build_aar(
        arm64_so=args.arm64_so,
        x86_64_so=args.x86_64_so,
        arm64_entry_a=args.arm64_entry_a,
        x86_64_entry_a=args.x86_64_entry_a,
        arm64_agdk_a=args.arm64_agdk_a,
        x86_64_agdk_a=args.x86_64_agdk_a,
        llvm_ar=args.llvm_ar,
        entry_stl=args.entry_stl,
        classes_jar_bytes=classes_jar_bytes,
        include_dir=include_dir,
        entry_headers=agdk_headers(args.repo_root),
        notices_path=notices,
        out_aar=args.out,
        version=args.version or project_version(args.repo_root),
        api_level=args.api,
        ndk_major=args.ndk,
        package=args.package,
    )
    print(f"PASS: packaged Prefab v2 AAR -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
