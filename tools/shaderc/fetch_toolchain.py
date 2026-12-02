#!/usr/bin/env python3
"""Install the pinned DXC and SPIRV-Cross that shaderc needs for SPIR-V and MSL (Windows x64).

Usage: python tools/shaderc/fetch_toolchain.py --dest DIR [--github-env]

Versions and hashes come from tools/shaderc/toolchain.json.
  - DXC: downloads the release archive, checks its size and sha256 before opening it, and
    extracts only the compiler and licence files into DIR/dxc-<version>/.
  - SPIRV-Cross: there are no binary releases. Clones the pinned tag, checks that it resolves to
    the pinned commit, and builds the command-line tool with CMake (Release) into
    DIR/spirv-cross-<tag>/. Needs git, CMake and a C++ compiler.
A finished install is marked and reused on the next run. Prints LNV_DXC=... and
LNV_SPIRV_CROSS=...; --github-env also appends them to $GITHUB_ENV.
SPDX-License-Identifier: MIT
"""
import argparse
import hashlib
import json
import os
import pathlib
import shutil
import stat
import subprocess
import sys
import urllib.request
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
MARKER = ".lnv-toolchain.json"


def log(msg):
    print(f"fetch_toolchain: {msg}", flush=True)


def rmtree(path):
    def make_writable(func, p, _exc):
        os.chmod(p, stat.S_IWRITE)   # git marks its object files read-only on Windows
        func(p)
    if path.exists():
        shutil.rmtree(path, onerror=make_writable)


def is_installed(path, record):
    try:
        return json.loads((path / MARKER).read_text(encoding="utf-8")) == record
    except (OSError, ValueError):
        return False


def mark_installed(path, record):
    (path / MARKER).write_text(json.dumps(record, sort_keys=True) + "\n", encoding="utf-8")


def download(url, size, sha256, dest):
    """Download url to dest; raise unless size and sha256 match (no unverified file is left behind)."""
    part = dest.with_name(dest.name + ".part")
    digest, n = hashlib.sha256(), 0
    with urllib.request.urlopen(url, timeout=60) as resp, open(part, "wb") as f:
        while True:
            chunk = resp.read(1 << 20)
            if not chunk:
                break
            digest.update(chunk)
            n += len(chunk)
            f.write(chunk)
    if n != size or digest.hexdigest() != sha256:
        part.unlink()
        raise RuntimeError(f"{url}: got {n} bytes with sha256 {digest.hexdigest()}; expected {size} bytes with sha256 {sha256}")
    part.replace(dest)


def fetch_dxc(dest, work, pin):
    plat = pin.get(sys.platform)
    if plat is None:
        raise RuntimeError(f"no pinned DXC for {sys.platform}; shaderc also needs fxc, so it runs on Windows only")
    target = dest / f"dxc-{pin['version']}"
    exe = target / plat["exe"]
    record = {"dxc": pin["version"], "sha256": plat["sha256"], "files": plat["files"]}
    if is_installed(target, record) and exe.is_file():
        log(f"DXC {pin['version']} already installed in {target}")
        return exe
    archive = work / pathlib.PurePosixPath(plat["url"]).name
    log(f"downloading {plat['url']}")
    download(plat["url"], plat["size"], plat["sha256"], archive)
    log(f"sha256 {plat['sha256']} verified")
    rmtree(target)
    with zipfile.ZipFile(archive) as z:
        for name in plat["files"]:        # fixed names from toolchain.json, never paths from the archive
            out = target / name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(z.read(name))
    mark_installed(target, record)
    return exe


def run(cmd, capture=False):
    res = subprocess.run(cmd, check=True, text=True, capture_output=capture)
    return res.stdout if capture else None


def fetch_spirv_cross(dest, work, pin):
    target = dest / f"spirv-cross-{pin['tag']}"
    exe = target / "bin" / ("spirv-cross.exe" if os.name == "nt" else "spirv-cross")
    record = {"spirv_cross": pin["tag"], "commit": pin["commit"]}
    if is_installed(target, record) and exe.is_file():
        log(f"SPIRV-Cross {pin['tag']} already installed in {target}")
        return exe
    src, build = work / "SPIRV-Cross", work / "spirv-cross-build"
    log(f"cloning {pin['repository']} at {pin['tag']}")
    run(["git", "-c", "advice.detachedHead=false", "clone", "--quiet", "--depth", "1", "--branch", pin["tag"],
         pin["repository"], str(src)])
    head = run(["git", "-C", str(src), "rev-parse", "HEAD"], capture=True).strip()
    if head != pin["commit"]:
        raise RuntimeError(f"SPIRV-Cross tag {pin['tag']} is commit {head}, expected {pin['commit']}")
    log(f"commit {head} verified; building")
    rmtree(target)
    run(["cmake", "-S", str(src), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release", "-DSPIRV_CROSS_CLI=ON",
         "-DSPIRV_CROSS_ENABLE_TESTS=OFF", "-DSPIRV_CROSS_SHARED=OFF", "-DSPIRV_CROSS_STATIC=ON",
         f"-DCMAKE_INSTALL_PREFIX={target}"])
    run(["cmake", "--build", str(build), "--config", "Release", "--parallel"])
    run(["cmake", "--install", str(build), "--config", "Release"])
    for extra in ("include", "lib", "share"):     # only the command-line tool is needed
        rmtree(target / extra)
    shutil.copy2(src / "LICENSE", target / "LICENSE")
    mark_installed(target, record)
    return exe


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dest", required=True, help="directory to install into (reused across runs)")
    ap.add_argument("--github-env", action="store_true", help="also append the variables to $GITHUB_ENV")
    args = ap.parse_args(argv)
    pins = json.loads((HERE / "toolchain.json").read_text(encoding="utf-8"))
    dest = pathlib.Path(args.dest).resolve()
    dest.mkdir(parents=True, exist_ok=True)
    work = dest / ".work"
    rmtree(work)
    work.mkdir()
    try:
        dxc = fetch_dxc(dest, work, pins["dxc"])
        spirv_cross = fetch_spirv_cross(dest, work, pins["spirv_cross"])
    except (OSError, RuntimeError, KeyError, zipfile.BadZipFile, subprocess.CalledProcessError) as e:
        print(f"fetch_toolchain: error: {e}", file=sys.stderr)
        return 1
    finally:
        rmtree(work)
    sys.path.insert(0, str(HERE))
    import shaderc
    try:
        shaderc.check_pinned(str(dxc), str(spirv_cross))
    except shaderc.ShaderError as e:
        print(f"fetch_toolchain: error: {e}", file=sys.stderr)
        return 1
    lines = [f"LNV_DXC={dxc.as_posix()}", f"LNV_SPIRV_CROSS={spirv_cross.as_posix()}"]
    for line in lines:
        print(line)
    if args.github_env:
        with open(os.environ["GITHUB_ENV"], "a", encoding="utf-8") as f:
            f.write("".join(line + "\n" for line in lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
