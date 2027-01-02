#!/usr/bin/env python3
"""A folder that `cmake --install` made of a program of lnv_add_app, seen with the tools of the system it is for (ADR-0024 section 5).

Windows: the resources of the .exe through the functions of Windows. macOS: plutil, iconutil, codesign (without an identity). Linux:
desktop-file-validate, appstreamcli, update-mime-database. Then the program runs, from another folder and without the one it was built in.

usage: check_app.py --folder FOLDER [--shared] [--require-tools]     the program is the one in tests/install/app
       check_app.py --folder FOLDER --ios [--launch]                 the same one, built for iOS; --launch: in the simulator that runs
SPDX-License-Identifier: MIT
"""
import argparse
import os
import pathlib
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

WANT = {
    "target": "app-smoke",
    "id": "org.example.app-smoke",
    "name": "\"Probe\" & <Söhne> \\ 图片 🎵",
    "version": "1.20.3",
    "copyright": "© 2027 Müller & Söhne",
    "description": "Shows what \"lnv_add_app\" makes & <nothing> else",
    "developer": "Müller & Söhne",
}
SIZES = [16, 20, 24, 32, 40, 48, 64, 256]


def check(fine, text):
    if not fine:
        raise RuntimeError(text)


def tool(cmd, required):
    """Runs one of the system's tools. One that is not there is a mistake only where --require-tools says so."""
    if shutil.which(cmd[0]) is None:
        check(not required, f"{cmd[0]} is not installed")
        print(f"check app: {cmd[0]} is not installed here, left out")
        return None
    r = subprocess.run([str(c) for c in cmd], capture_output=True, timeout=120)
    text = (r.stdout + r.stderr).decode("utf-8", "replace").strip()
    print("+", " ".join(str(c) for c in cmd), *([text] if text else []), sep="\n  " if text else " ")
    check(r.returncode == 0, f"{cmd[0]} says no ({r.returncode}): {text}")
    return text


def notices(path, shared):
    text = path.read_text(encoding="utf-8")
    titles = [part.split("\n", 1)[0].rsplit(" ", 1)[0] for part in text.split("=" * 78 + "\n")[1:]]
    check(text.startswith(WANT["name"] + " contains"), f"{path.name} begins with {text[:60]!r}")
    check(titles[0] == "Lunivect" and "Permission is hereby granted" in text, "the license of Lunivect is missing")
    if shared:
        check("Wuffs" in titles and "HarfBuzz" in titles, f"the shared library has more in it than {titles}")
    else:
        check(titles[1:] == ["Wuffs"], f"Core and Image have only Wuffs in them, and not {titles[1:]}")


def output(cmd, cwd):
    env = {k: v for k, v in os.environ.items() if k not in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH")}
    if os.name == "nt":
        env["PATH"] = os.path.join(os.environ["SystemRoot"], "System32")
    r = subprocess.run([str(c) for c in cmd], capture_output=True, timeout=60, cwd=cwd, env=env)
    check(r.returncode == 0, f"{cmd[0]} ended with {r.returncode}: {r.stderr.decode('utf-8', 'replace')}")
    lines = dict(line.split("=", 1) for line in r.stdout.decode("utf-8").replace("\r\n", "\n").splitlines())
    for key in ("id", "name", "version"):
        check(lines[key] == WANT[key], f"lnv_app_info.h: {key} is {lines[key]!r}")
    return lines


def windows(folder):
    import ctypes
    from ctypes import wintypes
    exe = folder / (WANT["target"] + ".exe")
    data = exe.read_bytes()
    pe, = struct.unpack("<I", data[60:64])
    subsystem, = struct.unpack("<H", data[pe + 24 + 68:pe + 24 + 70])
    check(subsystem == 2, f"the program has a console (subsystem {subsystem})")

    version = ctypes.WinDLL("version")
    size = version.GetFileVersionInfoSizeW(str(exe), None)
    check(size > 0, "no version information")
    block = ctypes.create_string_buffer(size)
    check(version.GetFileVersionInfoW(str(exe), 0, size, block), "GetFileVersionInfoW")

    def value(path):
        p, n = ctypes.c_void_p(), wintypes.UINT()
        if not version.VerQueryValueW(block, path, ctypes.byref(p), ctypes.byref(n)):
            return None
        return ctypes.string_at(p, n.value) if path == "\\" else ctypes.wstring_at(p)

    numbers = struct.unpack("<13I", value("\\")[:52])
    check((numbers[2], numbers[3]) == (1 << 16 | 20, 3 << 16), f"the version in numbers is {numbers[2]:#x} {numbers[3]:#x}")
    for key, want in (("ProductName", WANT["name"]), ("FileDescription", WANT["name"]), ("ProductVersion", WANT["version"]), ("FileVersion", WANT["version"]),
                      ("LegalCopyright", WANT["copyright"]), ("CompanyName", WANT["developer"]), ("OriginalFilename", exe.name)):
        got = value(f"\\StringFileInfo\\000004b0\\{key}")
        check(got == want, f"{key} is {got!r}, and not {want!r}")

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.LoadLibraryExW.restype = kernel.FindResourceW.restype = kernel.LoadResource.restype = kernel.LockResource.restype = ctypes.c_void_p
    kernel.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, ctypes.c_void_p, wintypes.DWORD]
    kernel.FindResourceW.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    kernel.LoadResource.argtypes = kernel.SizeofResource.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    kernel.LockResource.argtypes = kernel.FreeLibrary.argtypes = [ctypes.c_void_p]
    module = kernel.LoadLibraryExW(str(exe), None, 0x22)        # as data
    check(module, "LoadLibraryExW")

    def resource(kind, name):
        at = kernel.FindResourceW(module, name, kind)
        check(at, f"there is no resource {name} of type {kind}")
        return ctypes.string_at(kernel.LockResource(kernel.LoadResource(module, at)), kernel.SizeofResource(module, at))

    group = resource(14, 1)
    sizes = [(group[6 + 14 * i] or 256) for i in range(struct.unpack("<H", group[4:6])[0])]
    check(sizes == SIZES, f"the icon has the sizes {sizes}")
    for i in range(len(sizes)):
        bits, count, name = struct.unpack("<HIH", group[6 + 14 * i + 6:6 + 14 * i + 14])
        check(bits == 32 and len(resource(3, name)) == count, f"icon {sizes[i]}")
    manifest = resource(24, 1)
    kernel.FreeLibrary(module)
    ET.fromstring(manifest)
    for part in (b"PerMonitorV2", b"longPathAware", b"UTF-8</activeCodePage>", b"asInvoker"):
        check(part in manifest, f"the manifest has no {part.decode()}")

    lines = output([exe, "ключ 图"], folder)
    # These two come from the manifest: whether Windows has read it.
    check(lines["code page"] == "65001" and lines["dpi"] == "2" and lines["console"] == "0", f"the program says {lines}")
    check(lines["argument"] == "ключ 图", "main() gets its arguments in another code page")
    return folder / "THIRD_PARTY_NOTICES.txt"


def macos(folder, required):
    app = folder / (WANT["name"].replace("\\", "-").replace("<", "-").replace(">", "-").replace("\"", "-") + ".app")
    check(app.is_dir(), f"there is no {app.name}, but {[p.name for p in folder.iterdir()]}")
    contents = app / "Contents"
    tool(["plutil", "-lint", contents / "Info.plist"], required)
    info = plistlib.loads((contents / "Info.plist").read_bytes())
    for key, want in (("CFBundleName", WANT["name"]), ("CFBundleDisplayName", WANT["name"]), ("CFBundleIdentifier", WANT["id"]), ("CFBundleVersion", WANT["version"]),
                      ("CFBundleShortVersionString", WANT["version"]), ("NSHumanReadableCopyright", WANT["copyright"]),
                      ("LSApplicationCategoryType", "public.app-category.music"), ("CFBundleExecutable", WANT["target"])):
        check(info.get(key) == want, f"{key} is {info.get(key)!r}, and not {want!r}")
    check(info["CFBundleDocumentTypes"][0]["CFBundleTypeExtensions"] == ["flac", "mp3", "probe9"], "the types of files")
    with tempfile.TemporaryDirectory() as td:
        out = pathlib.Path(td) / "app.iconset"
        if tool(["iconutil", "-c", "iconset", contents / "Resources" / info["CFBundleIconFile"], "-o", out], required) is not None:
            names = sorted(p.name for p in out.iterdir())
            check(len(names) == 10, f"iconutil finds {names}")
    tool(["codesign", "--force", "--deep", "--sign", "-", app], required)
    tool(["codesign", "--verify", "--deep", "--strict", app], required)
    lines = output([contents / "MacOS" / info["CFBundleExecutable"]], folder)
    check(lines["bundle"] == WANT["id"], f"the program does not know its bundle: {lines}")
    return contents / "Resources" / "THIRD_PARTY_NOTICES.txt"


def ios(folder, launch):
    app = folder / (WANT["target"] + ".app")
    tool(["plutil", "-lint", app / "Info.plist"], True)
    info = plistlib.loads((app / "Info.plist").read_bytes())
    for key, want in (("CFBundleDisplayName", WANT["name"]), ("CFBundleIdentifier", WANT["id"]), ("CFBundleShortVersionString", WANT["version"]),
                      ("CFBundleExecutable", WANT["target"]), ("MinimumOSVersion", "15.0"), ("UIDeviceFamily", [1, 2])):
        check(info.get(key) == want, f"{key} is {info.get(key)!r}, and not {want!r}")
    check("UILaunchScreen" in info and info["CFBundleIcons"]["CFBundlePrimaryIcon"]["CFBundleIconName"] == "AppIcon", "the icon in Info.plist")
    catalog = tool(["xcrun", "assetutil", "--info", app / "Assets.car"], True)
    check('"AppIcon"' in catalog and "1024" in catalog, "Assets.car has no icon")
    for name in info["CFBundleIcons~ipad"]["CFBundlePrimaryIcon"]["CFBundleIconFiles"]:
        check(any(app.glob(name + "@2x*.png")), f"there is no {name}@2x.png")
    if launch:
        tool(["xcrun", "simctl", "install", "booted", app], True)
        said = tool(["xcrun", "simctl", "launch", "--console-pty", "booted", WANT["id"]], True)
        check(f"name={WANT['name']}" in said and f"bundle={WANT['id']}" in said, "the program has not said its name")
    return app / "THIRD_PARTY_NOTICES.txt"


def linux(folder, required):
    share, name = folder / "share", WANT["id"]
    desktop = share / "applications" / f"{name}.desktop"
    tool(["desktop-file-validate", desktop], required)
    lines = dict(line.split("=", 1) for line in desktop.read_text(encoding="utf-8").splitlines() if "=" in line)
    check(lines["Name"] == WANT["name"].replace("\\", "\\\\") and lines["Exec"] == "app-smoke %F" and lines["Icon"] == name, f"{lines}")
    check(lines["MimeType"] == "audio/flac;audio/mpeg;application/x-probe9;" and lines["Categories"] == "AudioVideo;Audio;", f"{lines}")
    meta = share / "metainfo" / f"{name}.metainfo.xml"
    tool(["appstreamcli", "validate", "--no-net", meta], required)
    root = ET.parse(meta).getroot()
    check(root.findtext("name") == WANT["name"] and root.findtext("summary") == WANT["description"], "the description for software centers")
    check(root.findtext("url") == "https://example.org/?a=1&b=2" and root.findtext("developer/name") == WANT["developer"], "the description for software centers")
    package = share / "mime" / "packages" / f"{name}.xml"
    check([g.get("pattern") for g in ET.parse(package).getroot().iter("{http://www.freedesktop.org/standards/shared-mime-info}glob")] == ["*.probe9"],
          "only the type that nobody knows is a new one")
    with tempfile.TemporaryDirectory() as td:
        shutil.copytree(share / "mime", pathlib.Path(td) / "mime")
        if tool(["update-mime-database", pathlib.Path(td) / "mime"], required) is not None:
            check("application/x-probe9:*.probe9" in (pathlib.Path(td) / "mime" / "globs").read_text(encoding="utf-8"), "update-mime-database has not taken it")
    for size in (16, 22, 24, 32, 48, 64, 128, 256, 512):
        data = (share / "icons" / "hicolor" / f"{size}x{size}" / "apps" / f"{name}.png").read_bytes()
        check(struct.unpack(">II", data[16:24]) == (size, size), f"the icon with {size} pixels")
    check((share / "icons" / "hicolor" / "scalable" / "apps" / f"{name}.svg").is_file(), "the icon as .svg")
    output([folder / "bin" / WANT["target"]], folder)
    return share / "doc" / WANT["target"] / "THIRD_PARTY_NOTICES.txt"


def check_folder(folder, shared, required):
    """What the install check calls: the folder is moved first."""
    with tempfile.TemporaryDirectory(prefix="lnv app ") as td:
        moved = pathlib.Path(td) / "somewhere else"
        shutil.copytree(folder, moved, symlinks=True)
        if os.name == "nt":
            path = windows(moved)
        elif sys.platform == "darwin":
            path = macos(moved, required)
        else:
            path = linux(moved, required)
        notices(path, shared)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--folder", required=True, type=pathlib.Path)
    parser.add_argument("--ios", action="store_true")
    parser.add_argument("--launch", action="store_true")
    parser.add_argument("--shared", action="store_true", help="it is linked with Lunivect::Lunivect")
    parser.add_argument("--require-tools", action="store_true", help="it is an error if one of the system's tools is missing")
    args = parser.parse_args()
    try:
        if args.ios:
            notices(ios(args.folder.resolve(), args.launch), False)
        else:
            check_folder(args.folder.resolve(), args.shared, args.require_tools)
    except RuntimeError as e:
        print(f"check app: ERROR: {e}", file=sys.stderr)
        return 1
    print("check app: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
