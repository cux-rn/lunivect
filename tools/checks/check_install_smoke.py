#!/usr/bin/env python3
"""Out-of-tree installed SDK smoke check (T4S-SDK-01, ADR-0018, KI-024).

Installs a built Lunivect tree to a fresh temporary prefix, verifies the installed layout
(headers, CMake config, CLI tools, notices), and configures/builds/runs tests/install/ in
both static (module targets + private lunivect-deps closure) and shared (Lunivect::Lunivect)
modes outside the source and build trees. Also builds and runs examples/custom-widget as an application developer
would: from the files of the SDK archive, with the CMakeLists.txt that comes with it.

Usage:
  python tools/checks/check_install_smoke.py --build-dir build/win-msvc-release [--require-shared]
  python tools/checks/check_install_smoke.py --archive dist/lunivect-0.1.0-linux-x64.tar.gz [--build-dir DIR] [--require-shared]
SPDX-License-Identifier: MIT
"""
import argparse
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
SMOKE_SRC = ROOT / "tests" / "install"


def run(cmd, cwd=None, env=None):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    res = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env)
    if res.returncode != 0:
        raise RuntimeError(f"command failed ({res.returncode}): {' '.join(str(c) for c in cmd)}")


def read_cmake_cache(build_dir):
    cache = {}
    p = build_dir / "CMakeCache.txt"
    if not p.is_file():
        return cache
    for line in p.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line:
            continue
        lhs, val = line.split("=", 1)
        key = lhs.split(":", 1)[0]
        cache[key] = val
    return cache


def verify_installed_files(prefix):
    exe = ".exe" if os.name == "nt" else ""
    required = [
        prefix / "include" / "lunivect" / "core.h",
        prefix / "include" / "lunivect.h",
        prefix / "bin" / f"layoutc{exe}",
        prefix / "bin" / f"lnvl-ls{exe}",
        prefix / "bin" / f"svgc{exe}",
    ]
    missing = [str(p.relative_to(prefix)) for p in required if not p.is_file()]
    for legal in ("LICENSE", "TRADEMARK.md", "THIRD_PARTY_NOTICES.txt"):
        if not (prefix / legal).is_file() and not (prefix / "share" / "doc" / "lunivect" / legal).is_file():
            missing.append(f"{legal} (or share/doc/lunivect/{legal})")
    # CMake config lives under lib/ or lib64/ depending on GNUInstallDirs.
    cfg = list(prefix.glob("lib*/cmake/Lunivect/LunivectConfig.cmake"))
    if not cfg:
        missing.append("lib*/cmake/Lunivect/LunivectConfig.cmake")
    if missing:
        raise RuntimeError(f"installed prefix missing expected files: {', '.join(missing)}")
    return cfg[0], prefix / "bin" / f"layoutc{exe}"


def has_shared_library(prefix):
    if (prefix / "bin" / "lunivect.dll").is_file():
        return True
    for lib_dir in prefix.glob("lib*"):
        if not lib_dir.is_dir():
            continue
        for pat in ("liblunivect.so*", "liblunivect*.dylib"):
            if any(lib_dir.glob(pat)):
                return True
    return False


def run_consumer(mode, prefix, work_dir, cache, build_type):
    bdir = work_dir / f"consumer-{mode}"
    cmd = [
        "cmake",
        "-S", str(SMOKE_SRC),
        "-B", str(bdir),
        "-G", "Ninja",
        f"-DCMAKE_BUILD_TYPE={build_type}",
        f"-DCMAKE_PREFIX_PATH={prefix}",
        f"-DLNV_SMOKE_MODE={mode}",
    ]
    c_compiler = cache.get("CMAKE_C_COMPILER")
    if c_compiler:
        cmd.append(f"-DCMAKE_C_COMPILER={c_compiler}")
    if mode == "static":
        cxx_compiler = cache.get("CMAKE_CXX_COMPILER")
        if cxx_compiler:
            cmd.append(f"-DCMAKE_CXX_COMPILER={cxx_compiler}")
    elif mode == "shared":
        # Shared Lunivect::Lunivect consumers must not require Fontconfig dev files (PR #196 review).
        cmd.append("-DCMAKE_DISABLE_FIND_PACKAGE_Fontconfig=ON")
    run(cmd)
    run(["cmake", "--build", str(bdir)])
    exe = bdir / ("lnv_install_smoke.exe" if os.name == "nt" else "lnv_install_smoke")
    run([exe])


def run_example(sdk_dir, work_dir, cache, build_type):
    """examples/custom-widget of an unpacked SDK: nothing but what is in the archive."""
    bdir = work_dir / "example-custom-widget"
    cmd = [
        "cmake",
        "-S", str(sdk_dir / "examples" / "custom-widget"),
        "-B", str(bdir),
        "-G", "Ninja",
        f"-DCMAKE_BUILD_TYPE={build_type}",
        f"-DCMAKE_PREFIX_PATH={sdk_dir}",
    ]
    for name in ("CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER"):
        if cache.get(name):
            cmd.append(f"-D{name}={cache[name]}")
    run(cmd)
    run(["cmake", "--build", str(bdir)])
    run(["ctest", "--test-dir", str(bdir), "--output-on-failure", "--timeout", "120"])


def run_pkgconfig(sdk_dir, work_dir, cache):
    """tests/install/smoke_consumer.c against the shared library, with nothing but the compiler and what pkg-config says."""
    tool = next((t for t in ("pkg-config", "pkgconf") if shutil.which(t)), None)
    found = list(sdk_dir.glob("lib*/pkgconfig/lunivect.pc"))
    if not found:
        raise RuntimeError("the SDK has no lunivect.pc, though LNV_INSTALL_PKGCONFIG is on")
    if tool is None:
        print("install smoke: no pkg-config on this machine; lunivect.pc is installed and was not used")
        return
    compiler = cache.get("CMAKE_C_COMPILER") or next(
        (shutil.which(c) for c in (("cl", "clang-cl") if os.name == "nt" else ("cc", "gcc", "clang")) if shutil.which(c)),
        None,
    )
    if not compiler:
        raise RuntimeError("no C compiler found for pkg-config smoke check")
    msvc = pathlib.Path(compiler).stem.lower() in ("cl", "clang-cl")
    env = dict(os.environ, PKG_CONFIG_PATH=str(found[0].parent))
    flags = subprocess.run([tool, "--cflags", "--libs"] + (["--msvc-syntax"] if msvc else []) + ["lunivect"],
                           env=env, capture_output=True, text=True)
    if flags.returncode != 0:
        raise RuntimeError(f"{tool}: {flags.stderr.strip()}")
    print(f"install smoke: {tool} says: {flags.stdout.strip()}")
    folder = work_dir / "pkgconfig"
    folder.mkdir()
    exe = folder / ("smoke.exe" if os.name == "nt" else "smoke")
    words = shlex.split(flags.stdout.replace("\\", "/"))
    # The header and the source that run_consumer has had svgc make.
    pictures = next((work_dir / "consumer-shared").rglob("smoke_pictures.h"))
    source = [str(SMOKE_SRC / "smoke_consumer.c"), str(pictures.with_suffix(".c")), "-DLNV_SMOKE_SHARED=1", f"-I{pictures.parent}"]
    if msvc:
        compile_only = [w for w in words if not w.lower().startswith("/libpath") and not w.lower().endswith(".lib")]
        link = [w for w in words if w not in compile_only]
        run([compiler, "/nologo", "/std:c17", "/utf-8", "/MD", *compile_only, *source, f"/Fe{exe}", "/link", *link], cwd=folder)
    else:
        run([compiler, "-std=c17", *source, *words, "-o", str(exe)], cwd=folder)
    env = dict(os.environ)
    where = "PATH" if os.name == "nt" else "DYLD_LIBRARY_PATH" if sys.platform == "darwin" else "LD_LIBRARY_PATH"
    library = sdk_dir / "bin" if os.name == "nt" else found[0].parent.parent
    env[where] = str(library) + os.pathsep + env.get(where, "")
    run([exe], env=env)
    print("install smoke: the program that pkg-config helped to build runs")


def unpack_sdk_archive(archive_path, work_dir):
    if not archive_path.is_file():
        raise RuntimeError(f"SDK archive not found: {archive_path}")
    dest = work_dir / "sdk"
    dest.mkdir()
    shutil.unpack_archive(str(archive_path), str(dest))
    roots = [p for p in dest.iterdir() if p.is_dir()]
    if len(roots) != 1:
        raise RuntimeError(f"expected one folder in the SDK archive, found {[p.name for p in roots]}")
    return roots[0]


def unpack_sdk(out_dir, work_dir):
    archives = [p for p in out_dir.iterdir() if p.name.endswith((".zip", ".tar.gz"))]
    if len(archives) != 1:
        raise RuntimeError(f"expected one SDK archive in {out_dir}, found {[p.name for p in archives]}")
    return unpack_sdk_archive(archives[0], work_dir)


def run_negative_config_checks(prefix, cfg_path, work_dir, cache):
    """Verify LunivectConfig.cmake guards: SDL3 version mismatch & missing Fontconfig for static Text."""
    cfg_text = cfg_path.read_text(encoding="utf-8").replace("\r\n", "\n")
    extra_args = ["-G", "Ninja"]
    c_compiler = cache.get("CMAKE_C_COMPILER")
    if c_compiler:
        extra_args.append(f"-DCMAKE_C_COMPILER={c_compiler}")

    def cache_on(key, default="OFF"):
        return cache.get(key, default).upper() in ("ON", "TRUE", "1")

    # 1. Pre-existing SDL3::SDL3-static with wrong version must FATAL_ERROR whenever Platform is enabled.
    sdl_ver_m = re.search(r"find_dependency\(\s*SDL3\s+([0-9]+\.[0-9]+\.[0-9]+)\s+EXACT", cfg_text)
    sdl_guard_m = re.search(r"if\(\s*(?:ON|TRUE|1)\s*\)\s*\n\s*if\(\s*NOT\s+TARGET\s+SDL3::SDL3-static\s*\)", cfg_text)
    expect_sdl_guard = cache_on("LNV_ENABLE_PLATFORM", "ON") and not cache_on("LNV_BUILD_SHARED_ONLY", "OFF")
    if expect_sdl_guard and (sdl_ver_m is None or sdl_guard_m is None):
        raise RuntimeError(
            f"{cfg_path}: expected SDL3 EXACT version guard in LunivectConfig.cmake "
            "(LNV_ENABLE_PLATFORM is ON, cannot silently skip negative check)"
        )
    if sdl_ver_m is not None and sdl_guard_m is not None:
        expected_sdl_ver = sdl_ver_m.group(1)
        src_dir = work_dir / "neg-sdl3-src"
        bld_dir = work_dir / "neg-sdl3-bld"
        src_dir.mkdir(parents=True, exist_ok=True)
        (src_dir / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.25)\n"
            "project(NegSdl3 LANGUAGES C)\n"
            "add_library(SDL3::SDL3-static STATIC IMPORTED)\n"
            "set_target_properties(SDL3::SDL3-static PROPERTIES VERSION \"3.2.0\")\n"
            "find_package(Lunivect CONFIG REQUIRED COMPONENTS Platform)\n",
            encoding="utf-8",
        )
        res = subprocess.run(
            ["cmake", "-S", str(src_dir), "-B", str(bld_dir), *extra_args, f"-DCMAKE_PREFIX_PATH={prefix}"],
            capture_output=True, text=True,
        )
        combined = res.stdout + res.stderr
        norm = " ".join(combined.split())
        if res.returncode == 0 or expected_sdl_ver not in norm or "Lunivect::Lunivect" not in norm:
            raise RuntimeError(
                f"expected SDL3 version mismatch to FATAL_ERROR mentioning {expected_sdl_ver} and Lunivect::Lunivect; "
                f"rc={res.returncode}\n{combined}"
            )
        print(f"install smoke: SDL3::SDL3-static version mismatch guard PASS ({expected_sdl_ver})")

    # 2. When built with Fontconfig (Linux + Text), missing Fontconfig must fail static Text/App with helpful message.
    fc_guard_m = re.search(r"if\(\s*(?:ON|TRUE|1)\s*\)\s*\n\s*find_package\(\s*Fontconfig\s+QUIET\s*\)", cfg_text)
    expect_fc_guard = sys.platform.startswith("linux") and cache_on("LNV_ENABLE_TEXT", "ON")
    if expect_fc_guard and fc_guard_m is None:
        raise RuntimeError(
            f"{cfg_path}: expected Fontconfig guard in LunivectConfig.cmake on Linux with LNV_ENABLE_TEXT=ON "
            "(cannot silently skip negative check)"
        )
    if fc_guard_m is not None:
        src_dir = work_dir / "neg-fc-src"
        bld_dir = work_dir / "neg-fc-bld"
        src_dir.mkdir(parents=True, exist_ok=True)
        (src_dir / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.25)\n"
            "project(NegFc LANGUAGES C)\n"
            "find_package(Lunivect CONFIG REQUIRED COMPONENTS App)\n",
            encoding="utf-8",
        )
        res = subprocess.run(
            [
                "cmake", "-S", str(src_dir), "-B", str(bld_dir),
                *extra_args,
                f"-DCMAKE_PREFIX_PATH={prefix}",
                "-DCMAKE_DISABLE_FIND_PACKAGE_Fontconfig=ON",
            ],
            capture_output=True, text=True,
        )
        combined = res.stdout + res.stderr
        norm = " ".join(combined.split())
        expected_msg = " ".join(
            "static Lunivect::Text needs fontconfig development files; install them or link Lunivect::Lunivect".split()
        )
        if res.returncode == 0 or expected_msg not in norm:
            raise RuntimeError(
                f"expected missing Fontconfig for static App to fail with '{expected_msg}'; "
                f"rc={res.returncode}\n{combined}"
            )
        print("install smoke: missing Fontconfig static Text/App guard PASS")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--build-dir", type=pathlib.Path, default=None,
                    help="existing Lunivect build directory (required unless --archive is given)")
    ap.add_argument("--archive", type=pathlib.Path, default=None,
                    help="existing packaged SDK archive (.zip or .tar.gz) to unpack and smoke-test directly")
    ap.add_argument("--require-shared", action="store_true",
                    help="fail if the installed prefix does not include Lunivect::Lunivect shared library")
    ap.add_argument("--work-dir", type=pathlib.Path, default=None,
                    help="optional persistent working directory (default: temporary directory)")
    args = ap.parse_args(argv)

    if args.build_dir is None and args.archive is None:
        ap.error("at least one of --build-dir or --archive is required")

    build_dir = args.build_dir.resolve() if args.build_dir is not None else None
    cache = read_cmake_cache(build_dir) if build_dir is not None else {}
    build_type = cache.get("CMAKE_BUILD_TYPE") or "Release"

    tmp_ctx = None
    if args.work_dir is not None:
        work_dir = args.work_dir.resolve()
        if work_dir.exists():
            shutil.rmtree(work_dir)
        work_dir.mkdir(parents=True, exist_ok=True)
    else:
        tmp_ctx = tempfile.TemporaryDirectory(prefix="lnv_install_smoke_")
        work_dir = pathlib.Path(tmp_ctx.name)

    try:
        if args.archive is not None:
            archive_path = args.archive.resolve()
            run([
                sys.executable,
                str(ROOT / "tools" / "sdk" / "package_sdk.py"),
                "--verify-archive", str(archive_path),
            ])
            sdk = unpack_sdk_archive(archive_path, work_dir)
            prefix = sdk
            has_shared = has_shared_library(prefix)
            if args.require_shared and not has_shared:
                raise RuntimeError("--require-shared set, but unpacked SDK archive has no shared Lunivect library")
            has_pkgconfig = bool(list(sdk.glob("lib*/pkgconfig/lunivect.pc")))
        else:
            has_shared = cache.get("LNV_BUILD_SHARED", "OFF").upper() in ("ON", "TRUE", "1")
            if args.require_shared and not has_shared:
                print("install smoke: error: --require-shared set, but LNV_BUILD_SHARED is OFF in build dir",
                      file=sys.stderr)
                return 1
            prefix = work_dir / "prefix"
            run(["cmake", "--install", str(build_dir), "--prefix", str(prefix)])
            sdk = None
            has_pkgconfig = cache.get("LNV_INSTALL_PKGCONFIG") == "ON"

        cfg, layoutc = verify_installed_files(prefix)
        print(f"install smoke: verified installed SDK prefix ({cfg.relative_to(prefix)})")

        # Verify installed CLI tool runs standalone from prefix/bin.
        res = subprocess.run([str(layoutc), "--version"], capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"installed layoutc --version failed ({res.returncode}): {res.stderr}")
        sample_lnvl = work_dir / "sample.lnvl"
        sample_lnvl.write_text('--! lnvl 1\n{ Column; { Text; text = "ok"; }; }\n', encoding="utf-8")
        res = subprocess.run([str(layoutc), "check", str(sample_lnvl)], capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"installed layoutc check failed ({res.returncode}): {res.stdout}{res.stderr}")
        print(f"install smoke: installed layoutc PASS ({res.stdout.strip() or 'ok'})")

        # Out-of-tree static consumption (verifies KI-024 + all lunivect-deps closure).
        run_consumer("static", prefix, work_dir, cache, build_type)

        # Out-of-tree shared consumption (Lunivect::Lunivect).
        if has_shared:
            run_consumer("shared", prefix, work_dir, cache, build_type)
        else:
            print("install smoke: LNV_BUILD_SHARED=OFF; skipping shared mode")

        # Negative config guards (SDL3 version mismatch, Linux Fontconfig missing for static Text).
        run_negative_config_checks(prefix, cfg, work_dir, cache)

        if sdk is None:
            # Reproducible SDK release archive + SBOM + SHA256SUMS verification (T4S-SDK-01, ADR-0018 §4.2-4.3).
            sdk_out = work_dir / "sdk-archive"
            run([
                sys.executable,
                str(ROOT / "tools" / "sdk" / "package_sdk.py"),
                "--prefix", str(prefix),
                "--out", str(sdk_out),
                "--check-reproducible",
            ])
            sdk = unpack_sdk(sdk_out, work_dir)
        run_example(sdk, work_dir, cache, build_type)
        if has_shared and has_pkgconfig:
            run_pkgconfig(sdk, work_dir, cache)
    except RuntimeError as e:
        print(f"install smoke: ERROR: {e}", file=sys.stderr)
        return 1
    finally:
        if tmp_ctx is not None:
            tmp_ctx.cleanup()

    print("install smoke: ALL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
