#!/usr/bin/env python3
"""Reproducible Lunivect SDK release packager and verifier (T4S-SDK-01, ADR-0018 §4.2-4.3).

Packages an installed Lunivect prefix (`cmake --install`) into a deterministic archive
matching the ADR-0018 §4.2 desktop SDK layout:

    lunivect-<version>-<os>-<arch>/
      include/lunivect/...
      lib/... (or lib64/...)        # static module libs, lunivect-deps/, CMake config
      bin/...                       # layoutc, lnvl-ls, svgc, lunivect.dll (Windows)
      docs/...                      # API reference, widgets, layout language, guides, migration guide, SKILL.md, llms.txt
      schemas/..., specs/...        # what those point to
      examples/..., apps/...        # those that the guides and SKILL.md point to
      LICENSE
      TRADEMARK.md
      THIRD_PARTY_NOTICES.txt
      SBOM.spdx.json                # deterministic SPDX 2.3 JSON from tools/deps/deps.py
      SHA256SUMS.txt                # sorted SHA-256 of every regular file in the SDK

Usage:
  python tools/sdk/package_sdk.py --prefix PREFIX --out OUTDIR [--platform windows-x64]
                                  [--version 1.0.0] [--format auto|zip|tar.gz]
                                  [--check-reproducible]
  python tools/sdk/package_sdk.py --verify-archive OUTDIR/lunivect-0.1.0-windows-x64.zip

SPDX-License-Identifier: MIT
"""
import argparse
import gzip
import hashlib
import io
import json
import os
import pathlib
import platform
import posixpath
import re
import shutil
import stat
import sys
import tarfile
import tempfile
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "deps"))
import deps as deps_tool  # noqa: E402

LEGAL_FILES = ("LICENSE", "TRADEMARK.md", "THIRD_PARTY_NOTICES.txt")
KNOWN_MODULES = (
    "core",
    "gpu",
    "render2d",
    "platform",
    "image",
    "text",
    "animation",
    "ui",
    "inspect",
    "layout",
    "app",
    "audio",
    "media",
    "game2d",
)
# Files under bin/ that are data/metadata rather than executable binaries.
NON_EXEC_BIN_SUFFIXES = {".pdb", ".txt", ".md", ".json", ".cmake", ".lib", ".a"}


class SdkPackageError(RuntimeError):
    """Raised when an installed SDK prefix or archive fails validation."""


def read_project_version(repo_root: pathlib.Path) -> str:
    cmake = (repo_root / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r"project\s*\(\s*Lunivect\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)", cmake)
    if not m:
        raise SdkPackageError("could not find 'project(Lunivect VERSION X.Y.Z)' in CMakeLists.txt")
    return m.group(1)


def detect_platform() -> str:
    sys_name = platform.system().lower()
    if sys_name == "windows":
        os_tag = "windows"
    elif sys_name == "darwin":
        os_tag = "macos"
    elif sys_name == "linux":
        os_tag = "linux"
    else:
        os_tag = re.sub(r"[^a-z0-9]+", "-", sys_name).strip("-") or "unknown"

    mach = platform.machine().lower()
    if mach in ("amd64", "x86_64", "x64"):
        arch_tag = "x64"
    elif mach in ("arm64", "aarch64"):
        arch_tag = "arm64"
    elif mach in ("i386", "i686", "x86"):
        arch_tag = "x86"
    else:
        arch_tag = re.sub(r"[^a-z0-9]+", "-", mach).strip("-") or "unknown"
    return f"{os_tag}-{arch_tag}"


def resolve_format(fmt: str, plat: str) -> str:
    if fmt == "auto":
        return "zip" if plat.startswith("windows-") else "tar.gz"
    if fmt not in ("zip", "tar.gz"):
        raise SdkPackageError(f"unsupported archive format '{fmt}' (expected auto, zip, or tar.gz)")
    return fmt


def infer_installed_modules(prefix: pathlib.Path) -> list[str]:
    """Infer enabled Lunivect modules from installed static libraries or CMake target configs."""
    found = set()
    for lib_dir in sorted(prefix.glob("lib*")):
        if not lib_dir.is_dir():
            continue
        for item in lib_dir.iterdir():
            name = item.name.lower()
            for mod in KNOWN_MODULES:
                if name in (f"liblunivect_{mod}.a", f"lunivect_{mod}.lib"):
                    found.add(mod)
    if not found:
        # Shared-only prefix: inspect CMake exported targets/config before giving up.
        cmake_names = {
            "core": ("Lunivect::Core", "lunivect_core"),
            "gpu": ("Lunivect::Gpu", "lunivect_gpu"),
            "render2d": ("Lunivect::Render2D", "lunivect_render2d"),
            "platform": ("Lunivect::Platform", "lunivect_platform"),
            "image": ("Lunivect::Image", "lunivect_image"),
            "text": ("Lunivect::Text", "lunivect_text"),
            "animation": ("Lunivect::Animation", "lunivect_animation"),
            "ui": ("Lunivect::UI", "lunivect_ui"),
            "inspect": ("Lunivect::Inspect", "lunivect_inspect"),
            "layout": ("Lunivect::Layout", "lunivect_layout"),
            "app": ("Lunivect::App", "lunivect_app"),
            "audio": ("Lunivect::Audio", "lunivect_audio"),
            "media": ("Lunivect::Media", "lunivect_media"),
            "game2d": ("Lunivect::Game2D", "lunivect_game2d"),
        }
        for cfg in sorted(prefix.glob("lib*/cmake/Lunivect/*.cmake")):
            if not cfg.is_file():
                continue
            txt = cfg.read_text(encoding="utf-8", errors="replace")
            for mod, needles in cmake_names.items():
                if any(n in txt for n in needles):
                    found.add(mod)
    if not found:
        raise SdkPackageError(
            "cannot infer enabled modules from installed prefix (no static module libraries or "
            "Lunivect::<Component> CMake targets found); pass --modules explicitly"
        )
    return [m for m in KNOWN_MODULES if m in found]


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def is_executable_entry(rel_posix: str, src_path: pathlib.Path | None) -> bool:
    """Deterministic cross-OS executable bit rule (never depends on host filesystem mode bits)."""
    _ = src_path
    parts = rel_posix.split("/")
    name = parts[-1]
    suffix = pathlib.PurePosixPath(name).suffix.lower()
    if parts[0] == "bin" and suffix not in NON_EXEC_BIN_SUFFIXES:
        return True
    if suffix in (".exe", ".dll", ".so", ".dylib"):
        return True
    if ".so." in name:
        return True
    return False


_DRIVE_PREFIX_RE = re.compile(r"^[A-Za-z]:")


def _validate_archive_rel_path(rel: str, label: str = "archive entry") -> None:
    if not rel or "\x00" in rel or "\\" in rel or rel.startswith("/") or _DRIVE_PREFIX_RE.match(rel):
        raise SdkPackageError(f"unsafe {label} path: {rel!r}")
    for seg in rel.split("/"):
        if seg in ("", ".", ".."):
            raise SdkPackageError(f"unsafe {label} path segment in {rel!r}")


def _validate_symlink_target_posix(rel_posix: str, raw_target: str, symlinks: dict[str, str] | None = None) -> str:
    if not raw_target or "\x00" in raw_target:
        raise SdkPackageError(f"empty or NUL symlink target: {rel_posix} -> {raw_target!r}")
    target_posix = raw_target.replace("\\", "/")
    if target_posix.startswith("/") or _DRIVE_PREFIX_RE.match(target_posix):
        raise SdkPackageError(f"absolute or drive-qualified symlink not allowed: {rel_posix} -> {raw_target!r}")
    cur = rel_posix
    seen = {cur}
    cur_target = target_posix
    for _ in range(32):
        joined = posixpath.join(posixpath.dirname(cur), cur_target)
        norm = posixpath.normpath(joined)
        if norm == ".." or norm.startswith("../") or norm.startswith("/") or _DRIVE_PREFIX_RE.match(norm):
            raise SdkPackageError(f"symlink escapes SDK prefix/archive: {rel_posix} -> {raw_target!r}")
        if symlinks is None or norm not in symlinks:
            return target_posix
        if norm in seen:
            raise SdkPackageError(f"symlink cycle inside archive: {rel_posix} -> {raw_target!r}")
        seen.add(norm)
        cur = norm
        nxt = symlinks[norm]
        if not nxt or "\x00" in nxt:
            raise SdkPackageError(f"invalid chained symlink target: {norm} -> {nxt!r}")
        cur_target = nxt.replace("\\", "/")
        if cur_target.startswith("/") or _DRIVE_PREFIX_RE.match(cur_target):
            raise SdkPackageError(f"absolute chained symlink target: {norm} -> {nxt!r}")
    raise SdkPackageError(f"symlink chain too deep: {rel_posix} -> {raw_target!r}")


def validate_symlink_within(prefix: pathlib.Path, link_path: pathlib.Path) -> str:
    target = os.readlink(link_path)
    rel_posix = link_path.relative_to(prefix).as_posix()
    target_posix = _validate_symlink_target_posix(rel_posix, target)
    if os.path.isabs(target):
        raise SdkPackageError(f"absolute symlink not allowed in SDK prefix: {link_path} -> {target}")
    resolved = (link_path.parent / target_posix).resolve()
    prefix_resolved = prefix.resolve()
    try:
        resolved.relative_to(prefix_resolved)
    except ValueError as exc:
        raise SdkPackageError(
            f"symlink escapes SDK prefix: {rel_posix} -> {target}"
        ) from exc
    return target_posix


def validate_prefix(prefix: pathlib.Path, plat: str) -> dict[str, pathlib.Path]:
    """Verify the installed prefix contains every mandatory ADR-0018 §4.2 SDK artifact."""
    if not prefix.is_dir():
        raise SdkPackageError(f"installed prefix does not exist: {prefix}")

    exe = ".exe" if plat.startswith("windows-") else ""
    # Allow inspecting a Windows prefix on non-Windows or vice versa by checking both if needed.
    def find_bin(stem: str) -> pathlib.Path | None:
        for cand in (prefix / "bin" / f"{stem}{exe}", prefix / "bin" / stem, prefix / "bin" / f"{stem}.exe"):
            if cand.is_file():
                return cand
        return None

    missing = []
    for rel in ("include/lunivect/core.h", "include/lunivect.h"):
        if not (prefix / rel).is_file():
            missing.append(rel)

    for tool in ("layoutc", "lnvl-ls", "svgc"):
        if find_bin(tool) is None:
            missing.append(f"bin/{tool}{exe}")

    cmake_cfgs = sorted(prefix.glob("lib*/cmake/Lunivect/LunivectConfig.cmake"))
    if not cmake_cfgs:
        missing.append("lib*/cmake/Lunivect/LunivectConfig.cmake")
    else:
        cmake_dir = cmake_cfgs[0].parent
        for extra in ("LunivectConfigVersion.cmake", "LunivectTargets.cmake", "LunivectSvg.cmake"):
            if not (cmake_dir / extra).is_file():
                missing.append(str((cmake_dir / extra).relative_to(prefix).as_posix()))

    has_lib = False
    for lib_dir in prefix.glob("lib*"):
        if not lib_dir.is_dir():
            continue
        for p in lib_dir.iterdir():
            if p.is_file() or p.is_symlink():
                n = p.name.lower()
                if n.endswith((".a", ".lib", ".dylib", ".so")) or ".so." in n:
                    has_lib = True
                    break
        if has_lib:
            break
    if not has_lib:
        missing.append("lib*/<static or shared Lunivect library>")

    legal_map: dict[str, pathlib.Path] = {}
    for fname in LEGAL_FILES:
        candidates = (
            prefix / fname,
            prefix / "share" / "doc" / "lunivect" / fname,
        )
        found = next((c for c in candidates if c.is_file()), None)
        if found is None:
            missing.append(f"share/doc/lunivect/{fname}")
        else:
            legal_map[fname] = found

    if missing:
        raise SdkPackageError(f"installed prefix missing required SDK files: {', '.join(missing)}")
    return legal_map


EXTERNAL_URL_RE = re.compile(r"https?://[^\s)>\"'`]+")
CITED_EXAMPLE_RE = re.compile(r"\b(examples|apps)/([A-Za-z0-9][A-Za-z0-9_-]*)")
# Only sources: there may be pictures and objects of a run in these folders.
EXAMPLE_SUFFIXES = {".c", ".cpp", ".gradle", ".h", ".hlsl", ".java", ".json", ".lnvl", ".lua", ".md", ".pbxproj", ".plist", ".properties", ".swift",
                    ".txt", ".xml"}
# What Gradle and Android Studio leave in a project.
EXAMPLE_LEFTOVERS = {".cxx", ".gradle", ".idea", "build", "libs", "local.properties"}


def cited_example_files(repo_root: pathlib.Path) -> list[tuple[str, pathlib.Path]]:
    """The files of each example and application that docs/guides or SKILL.md point to, as (path in the SDK, source)."""
    texts = sorted((repo_root / "docs" / "guides").glob("*.md"))
    if (repo_root / "SKILL.md").is_file():
        texts.append(repo_root / "SKILL.md")
    cited: dict[str, str] = {}
    for p in texts:
        body = EXTERNAL_URL_RE.sub("", p.read_text(encoding="utf-8"))
        for folder, name in CITED_EXAMPLE_RE.findall(body):
            cited.setdefault(f"{folder}/{name}", p.relative_to(repo_root).as_posix())
    out = []
    for name in sorted(cited):
        src = repo_root / name
        files = [p for p in sorted(src.rglob("*"))
                 if p.is_file() and not p.is_symlink() and p.suffix.lower() in EXAMPLE_SUFFIXES
                 and not EXAMPLE_LEFTOVERS & set(p.relative_to(src).parts)]
        if not files:
            raise SdkPackageError(f"{cited[name]} points to {name}, which has no files")
        out += [(f"{name}/{p.relative_to(src).as_posix()}", p) for p in files]
    return out


# What only the repository has: how Lunivect is made, not how it is used. A link to it from a document in the SDK becomes a link to
# the repository on the web. All other links have to lead to something in the SDK.
REPOSITORY_URL = "https://github.com/cux-rn/lunivect"
REPOSITORY_ONLY = (
    "KNOWN_ISSUES.md", "assets/branding", "docs/adr", "docs/architecture", "docs/decisions", "docs/handoff", "docs/known-issues",
    "docs/perf", "docs/rfc", "docs/status", "src", "tests", "third_party", "tools",
)
LINK_RE = re.compile(r"(\]\()([^)\s]+)(\))")


def link_docs(entries: dict[str, dict], sources: dict[str, str], repo_root: pathlib.Path) -> None:
    """Make the relative links of the documents right for the SDK. `sources`: path in the SDK -> path in the repository.

    Raises SdkPackageError with all links that lead nowhere, neither in the SDK nor to something of REPOSITORY_ONLY.
    """
    folders: set[str] = set()
    for rel in entries:
        while rel := posixpath.dirname(rel):
            folders.add(rel)
    placed: dict[str, str] = {}
    for rel in sorted(sources):
        placed.setdefault(sources[rel], rel)
    broken = []

    for rel, source in sorted(sources.items()):
        if not rel.endswith((".md", ".txt")):
            continue

        def fix(match: re.Match) -> str:
            target, _, part = match.group(2).partition("#")
            if not target or re.match(r"[a-z][a-z0-9+.-]*:", target):
                return match.group(0)
            wanted = posixpath.normpath(posixpath.join(posixpath.dirname(source), target))
            here = placed.get(wanted, wanted)
            if here in entries or here in folders:
                to = posixpath.relpath(here, posixpath.dirname(rel) or ".") + ("/" if target.endswith("/") else "")
            elif (repo_root / wanted).exists() and any(wanted == r or wanted.startswith(r + "/") for r in REPOSITORY_ONLY):
                to = f"{REPOSITORY_URL}/{'tree' if (repo_root / wanted).is_dir() else 'blob'}/main/{wanted}"
            else:
                broken.append(f"{source}: {match.group(2)}")
                return match.group(0)
            return f"{match.group(1)}{to}{'#' + part if part else ''}{match.group(3)}"

        lines = entries[rel]["data"].decode("utf-8").split("\n")
        code = False
        for i, line in enumerate(lines):
            if line.lstrip().startswith("```"):
                code = not code
            elif not code:
                lines[i] = LINK_RE.sub(fix, line)
        entries[rel]["data"] = "\n".join(lines).encode("utf-8")
    if broken:
        raise SdkPackageError("links that lead to nothing in the SDK (add the file, or change the link): " + "; ".join(broken))


def collect_entries(
    prefix: pathlib.Path,
    repo_root: pathlib.Path,
    version: str,
    plat: str,
    modules: list[str] | None,
    include_docs: bool,
) -> list[dict]:
    """Collect a sorted list of deterministic archive entries relative to the SDK root."""
    legal_map = validate_prefix(prefix, plat)
    entries: dict[str, dict] = {}
    sources: dict[str, str] = {}  # the documents, and where they are in the repository

    # 1. Everything from the installed prefix.
    for dirpath, dirnames, filenames in os.walk(prefix, topdown=True, followlinks=False):
        dirnames.sort()
        filenames.sort()
        cur = pathlib.Path(dirpath)
        # Check directory symlinks (os.walk puts symlinked dirs in dirnames when followlinks=False).
        keep_dirs = []
        for dname in dirnames:
            dpath = cur / dname
            if dpath.is_symlink():
                rel = dpath.relative_to(prefix).as_posix()
                target = validate_symlink_within(prefix, dpath)
                entries[rel] = {"kind": "symlink", "rel": rel, "target": target}
            else:
                keep_dirs.append(dname)
        dirnames[:] = keep_dirs

        for fname in filenames:
            fpath = cur / fname
            rel = fpath.relative_to(prefix).as_posix()
            if fpath.is_symlink():
                target = validate_symlink_within(prefix, fpath)
                entries[rel] = {"kind": "symlink", "rel": rel, "target": target}
            elif fpath.is_file():
                data = fpath.read_bytes()
                mode = 0o755 if is_executable_entry(rel, fpath) else 0o644
                entries[rel] = {"kind": "file", "rel": rel, "data": data, "mode": mode}

    # 2. Ensure top-level legal files exist at SDK root (ADR-0018 §4.2).
    for fname, src in legal_map.items():
        if fname not in entries:
            entries[fname] = {"kind": "file", "rel": fname, "data": src.read_bytes(), "mode": 0o644}

    # 3. Optional docs tree (ADR-0018 §4.2: docs/api/reference, docs/guides, docs/migration, SKILL.md, llms.txt; RFC-0043 §12.4:
    # what they point to).
    if include_docs:
        doc_dirs = (
            (repo_root / "docs" / "api" / "reference", "docs/api/reference"),
            (repo_root / "docs" / "api" / "widgets", "docs/api/widgets"),
            (repo_root / "docs" / "layout", "docs/layout"),
            (repo_root / "docs" / "guides", "docs/guides"),
        )
        for src_dir, dst_prefix in doc_dirs:
            if not src_dir.is_dir():
                continue
            for p in sorted(src_dir.rglob("*")):
                if p.is_file() and not p.is_symlink():
                    rel = f"{dst_prefix}/{p.relative_to(src_dir).as_posix()}"
                    if rel not in entries:
                        entries[rel] = {"kind": "file", "rel": rel, "data": p.read_bytes(), "mode": 0o644}
                        sources[rel] = p.relative_to(repo_root).as_posix()

        doc_files = (
            (repo_root / "docs" / "migration" / "0.x-to-1.0.md", "docs/migration/0.x-to-1.0.md"),
            (repo_root / "SKILL.md", "docs/SKILL.md"),
            (repo_root / "llms.txt", "docs/llms.txt"),
            (repo_root / "llms-full.txt", "docs/llms-full.txt"),
            (repo_root / "docs" / "api" / "theme-tokens.md", "docs/api/theme-tokens.md"),
            (repo_root / "docs" / "api" / "01-c-api-conventions.md", "docs/api/01-c-api-conventions.md"),
            (repo_root / "specs" / "1.0-stable-scope.md", "specs/1.0-stable-scope.md"),
            (repo_root / "specs" / "layout.ebnf", "specs/layout.ebnf"),
            (repo_root / "specs" / "lnvlb-format.md", "specs/lnvlb-format.md"),
        ) + tuple(
            (repo_root / "schemas" / f"{name}.schema.json", f"schemas/{name}.schema.json")
            for name in ("api", "events", "layout", "properties", "widgets")
        )
        for src_file, dst_rel in doc_files:
            if src_file.is_file() and dst_rel not in entries:
                entries[dst_rel] = {"kind": "file", "rel": dst_rel, "data": src_file.read_bytes(), "mode": 0o644}
                sources[dst_rel] = src_file.relative_to(repo_root).as_posix()
        for rel, src_file in cited_example_files(repo_root):
            if rel not in entries:
                entries[rel] = {"kind": "file", "rel": rel, "data": src_file.read_bytes(), "mode": 0o644}
                sources[rel] = src_file.relative_to(repo_root).as_posix()
        for rel in ("TRADEMARK.md", "share/doc/lunivect/TRADEMARK.md"):
            if rel in entries:
                sources[rel] = "TRADEMARK.md"
        link_docs(entries, sources, repo_root)

    # 4. Deterministic SPDX 2.3 SBOM (ADR-0018 §4.3).
    eff_modules = modules if modules else infer_installed_modules(prefix)
    sbom_text = deps_tool.sbom(repo_root, modules=eff_modules, version=version)
    entries["SBOM.spdx.json"] = {
        "kind": "file",
        "rel": "SBOM.spdx.json",
        "data": sbom_text.encode("utf-8"),
        "mode": 0o644,
    }

    # 5. Sorted SHA256SUMS.txt covering every regular file in the SDK (excluding itself).
    checksum_lines = []
    for rel in sorted(entries):
        if rel == "SHA256SUMS.txt":
            continue
        ent = entries[rel]
        if ent["kind"] == "file":
            checksum_lines.append(f"{sha256_bytes(ent['data'])}  {rel}\n")
    entries["SHA256SUMS.txt"] = {
        "kind": "file",
        "rel": "SHA256SUMS.txt",
        "data": "".join(checksum_lines).encode("utf-8"),
        "mode": 0o644,
    }

    return [entries[k] for k in sorted(entries)]


def write_zip_archive(archive_path: pathlib.Path, root_name: str, entries: list[dict]) -> None:
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive_path, mode="w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for ent in entries:
            arcname = f"{root_name}/{ent['rel']}"
            zi = zipfile.ZipInfo(filename=arcname, date_time=(1980, 1, 1, 0, 0, 0))
            zi.create_system = 3  # Unix permissions/symlinks consistently encoded across all host OSes
            if ent["kind"] == "symlink":
                zi.compress_type = zipfile.ZIP_STORED
                zi.external_attr = (stat.S_IFLNK | 0o777) << 16
                zf.writestr(zi, ent["target"].encode("utf-8"))
            else:
                zi.compress_type = zipfile.ZIP_DEFLATED
                zi.external_attr = (stat.S_IFREG | ent["mode"]) << 16
                zf.writestr(zi, ent["data"], compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)


def write_targz_archive(archive_path: pathlib.Path, root_name: str, entries: list[dict]) -> None:
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    with open(archive_path, "wb") as raw_f:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw_f, compresslevel=9, mtime=0) as gz:
            with tarfile.open(fileobj=gz, mode="w", format=tarfile.PAX_FORMAT) as tf:
                for ent in entries:
                    ti = tarfile.TarInfo(name=f"{root_name}/{ent['rel']}")
                    ti.mtime = 0
                    ti.uid = 0
                    ti.gid = 0
                    ti.uname = ""
                    ti.gname = ""
                    if ent["kind"] == "symlink":
                        ti.type = tarfile.SYMTYPE
                        ti.mode = 0o777
                        ti.linkname = ent["target"]
                        ti.size = 0
                        tf.addfile(ti)
                    else:
                        data = ent["data"]
                        ti.type = tarfile.REGTYPE
                        ti.mode = ent["mode"]
                        ti.size = len(data)
                        tf.addfile(ti, io.BytesIO(data))


def package_sdk(
    prefix: pathlib.Path,
    out_dir: pathlib.Path,
    repo_root: pathlib.Path,
    version: str,
    plat: str,
    fmt: str,
    modules: list[str] | None = None,
    include_docs: bool = True,
) -> tuple[pathlib.Path, pathlib.Path, str]:
    eff_fmt = resolve_format(fmt, plat)
    root_name = f"lunivect-{version}-{plat}"
    entries = collect_entries(prefix, repo_root, version, plat, modules, include_docs)

    archive_name = f"{root_name}.{eff_fmt}"
    archive_path = out_dir / archive_name
    if eff_fmt == "zip":
        write_zip_archive(archive_path, root_name, entries)
    else:
        write_targz_archive(archive_path, root_name, entries)

    digest = sha256_bytes(archive_path.read_bytes())
    sidecar = out_dir / f"{archive_name}.sha256"
    sidecar.write_bytes(f"{digest}  {archive_name}\n".encode("utf-8"))
    return archive_path, sidecar, digest


def verify_archive(archive_path: pathlib.Path) -> tuple[int, int]:
    """Verify archive layout, symlinks, SBOM JSON, and every SHA256SUMS.txt entry.

    Returns (regular_file_count, symlink_count).
    """
    if not archive_path.is_file():
        raise SdkPackageError(f"archive not found: {archive_path}")

    sidecar = pathlib.Path(f"{archive_path}.sha256")
    if sidecar.is_file():
        line = sidecar.read_text(encoding="utf-8").strip()
        expected_digest = sha256_bytes(archive_path.read_bytes())
        expected_line = f"{expected_digest}  {archive_path.name}"
        if line != expected_line:
            raise SdkPackageError(f"sidecar checksum mismatch in {sidecar.name}: got '{line}', expected '{expected_line}'")

    files: dict[str, bytes] = {}
    symlinks: dict[str, str] = {}
    seen_lower: dict[str, str] = {}
    roots = set()

    def register_rel(raw_full: str) -> str:
        if "\\" in raw_full or "\x00" in raw_full or raw_full.startswith("/") or _DRIVE_PREFIX_RE.match(raw_full):
            raise SdkPackageError(f"unsafe archive member path: {raw_full!r}")
        parts = raw_full.split("/", 1)
        if len(parts) != 2 or parts[0] in ("", ".", "..") or not parts[1]:
            raise SdkPackageError(f"unexpected archive entry outside SDK root: {raw_full!r}")
        roots.add(parts[0])
        rel = parts[1]
        _validate_archive_rel_path(rel)
        low = rel.lower()
        if low in seen_lower:
            raise SdkPackageError(f"duplicate or case-colliding archive entry: {rel!r} vs {seen_lower[low]!r}")
        seen_lower[low] = rel
        return rel

    name_lower = archive_path.name.lower()
    if name_lower.endswith(".zip"):
        with zipfile.ZipFile(archive_path, mode="r") as zf:
            for zi in zf.infolist():
                if zi.is_dir():
                    if "\\" in zi.filename or ".." in zi.filename.split("/"):
                        raise SdkPackageError(f"unsafe zip directory entry: {zi.filename!r}")
                    continue
                rel = register_rel(zi.filename)
                mode = (zi.external_attr >> 16) & 0o170000
                if mode == stat.S_IFLNK:
                    symlinks[rel] = zf.read(zi).decode("utf-8")
                else:
                    files[rel] = zf.read(zi)
    elif name_lower.endswith(".tar.gz"):
        with tarfile.open(archive_path, mode="r:gz") as tf:
            for ti in tf.getmembers():
                if ti.isdir():
                    if "\\" in ti.name or ".." in ti.name.split("/"):
                        raise SdkPackageError(f"unsafe tar directory entry: {ti.name!r}")
                    continue
                rel = register_rel(ti.name)
                if ti.issym():
                    symlinks[rel] = ti.linkname
                elif ti.isfile():
                    fobj = tf.extractfile(ti)
                    if fobj is None:
                        raise SdkPackageError(f"unable to read tar member: {ti.name}")
                    files[rel] = fobj.read()
                else:
                    raise SdkPackageError(f"unsupported tar member type for {ti.name}")
    else:
        raise SdkPackageError(f"unrecognized archive extension: {archive_path.name}")

    if len(roots) != 1:
        raise SdkPackageError(f"archive must contain exactly one top-level SDK root, got: {sorted(roots)}")

    # Verify required top-level files exist.
    for req in (*LEGAL_FILES, "SBOM.spdx.json", "SHA256SUMS.txt", "include/lunivect.h", "include/lunivect/core.h"):
        if req not in files:
            raise SdkPackageError(f"archive missing required file: {req}")

    # Verify SBOM.spdx.json parses and has SPDX-2.3 header.
    try:
        sbom_obj = json.loads(files["SBOM.spdx.json"].decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise SdkPackageError(f"invalid SBOM.spdx.json: {exc}") from exc
    if sbom_obj.get("spdxVersion") != "SPDX-2.3":
        raise SdkPackageError(f"unexpected SBOM spdxVersion: {sbom_obj.get('spdxVersion')!r}")

    # Verify symlinks (including chains) stay inside archive root across POSIX and Windows.
    for rel, target in symlinks.items():
        _validate_symlink_target_posix(rel, target, symlinks=symlinks)

    # Verify SHA256SUMS.txt matches every regular file 1-to-1.
    listed: dict[str, str] = {}
    for line in files["SHA256SUMS.txt"].decode("utf-8").splitlines():
        if not line:
            continue
        m = re.match(r"^([0-9a-f]{64})  (.+)$", line)
        if not m:
            raise SdkPackageError(f"malformed line in SHA256SUMS.txt: {line!r}")
        digest, rel = m.group(1), m.group(2)
        if rel in listed:
            raise SdkPackageError(f"duplicate entry in SHA256SUMS.txt: {rel}")
        listed[rel] = digest

    expected_keys = sorted(k for k in files if k != "SHA256SUMS.txt")
    if sorted(listed) != expected_keys:
        missing_in_sums = sorted(set(expected_keys) - set(listed))
        extra_in_sums = sorted(set(listed) - set(expected_keys))
        raise SdkPackageError(
            f"SHA256SUMS.txt coverage mismatch (missing={missing_in_sums[:5]}, extra={extra_in_sums[:5]})"
        )
    for rel, expected_digest in listed.items():
        actual = sha256_bytes(files[rel])
        if actual != expected_digest:
            raise SdkPackageError(f"SHA-256 mismatch for {rel}: expected {expected_digest}, got {actual}")

    return len(files), len(symlinks)


def check_reproducible(
    prefix: pathlib.Path,
    out_dir: pathlib.Path | None,
    repo_root: pathlib.Path,
    version: str,
    plat: str,
    fmt: str,
    modules: list[str] | None,
    include_docs: bool,
) -> tuple[pathlib.Path | None, str]:
    """Package twice from two differently-timestamped copies and assert byte-identical output."""
    with tempfile.TemporaryDirectory(prefix="lnv_sdk_repro_") as tmp:
        tmp_path = pathlib.Path(tmp)
        out_a = tmp_path / "run-a"
        out_b = tmp_path / "run-b"
        prefix_b = tmp_path / "prefix-copy-b"
        shutil.copytree(prefix, prefix_b, symlinks=True)

        # Mutate timestamps on prefix_b so any unnormalized mtime leaks into the archive.
        for dirpath, _, filenames in os.walk(prefix_b, followlinks=False):
            for fname in filenames:
                p = pathlib.Path(dirpath) / fname
                if not p.is_symlink():
                    os.utime(p, (1700000123, 1700000456))

        arc_a, side_a, dig_a = package_sdk(prefix, out_a, repo_root, version, plat, fmt, modules, include_docs)
        arc_b, side_b, dig_b = package_sdk(prefix_b, out_b, repo_root, version, plat, fmt, modules, include_docs)

        bytes_a = arc_a.read_bytes()
        bytes_b = arc_b.read_bytes()
        if bytes_a != bytes_b or dig_a != dig_b:
            raise SdkPackageError(
                f"SDK archive is NOT reproducible: run-a={dig_a} ({len(bytes_a)} B) vs "
                f"run-b={dig_b} ({len(bytes_b)} B)"
            )
        if side_a.read_bytes() != side_b.read_bytes():
            raise SdkPackageError("SDK sidecar .sha256 differs between runs")

        n_files, n_links = verify_archive(arc_a)
        print(
            f"package_sdk: reproducible PASS ({arc_a.name}, {len(bytes_a)} B, "
            f"{n_files} files, {n_links} symlinks, sha256={dig_a[:16]}...)"
        )

        final_arc = None
        if out_dir is not None:
            out_dir.mkdir(parents=True, exist_ok=True)
            final_arc = out_dir / arc_a.name
            final_side = out_dir / side_a.name
            shutil.copy2(arc_a, final_arc)
            shutil.copy2(side_a, final_side)
        return final_arc, dig_a


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--prefix", type=pathlib.Path, help="installed Lunivect SDK prefix")
    ap.add_argument("--out", type=pathlib.Path, default=None, help="output directory for archive and .sha256")
    ap.add_argument("--platform", default=None, help="target platform tag (e.g. windows-x64, linux-x64, macos-arm64)")
    ap.add_argument("--version", default=None, help="override SDK version (default: CMakeLists.txt project version)")
    ap.add_argument("--format", default="auto", choices=("auto", "zip", "tar.gz"), help="archive format")
    ap.add_argument("--modules", default=None, help="comma-separated enabled modules for SBOM.spdx.json")
    ap.add_argument("--root", type=pathlib.Path, default=ROOT, help="repository root")
    ap.add_argument("--no-docs", action="store_true", help="omit docs/ from the SDK archive")
    ap.add_argument("--check-reproducible", action="store_true",
                    help="package twice with mutated mtimes and assert byte-identical archives")
    ap.add_argument("--verify-archive", type=pathlib.Path, default=None,
                    help="verify an existing SDK archive and exit")
    args = ap.parse_args(argv)

    try:
        if args.verify_archive is not None:
            n_files, n_links = verify_archive(args.verify_archive.resolve())
            print(f"package_sdk: archive verified ({args.verify_archive.name}, {n_files} files, {n_links} symlinks)")
            return 0

        if args.prefix is None:
            ap.error("--prefix is required unless --verify-archive is given")
        if not args.check_reproducible and args.out is None:
            ap.error("--out is required unless --check-reproducible is given")

        repo_root = args.root.resolve()
        version = args.version or read_project_version(repo_root)
        plat = args.platform or detect_platform()
        modules = [m.strip().lower() for m in args.modules.split(",") if m.strip()] if args.modules else None
        include_docs = not args.no_docs

        if args.check_reproducible:
            check_reproducible(
                args.prefix.resolve(),
                args.out.resolve() if args.out is not None else None,
                repo_root,
                version,
                plat,
                args.format,
                modules,
                include_docs,
            )
            return 0

        arc, side, digest = package_sdk(
            args.prefix.resolve(),
            args.out.resolve(),
            repo_root,
            version,
            plat,
            args.format,
            modules,
            include_docs,
        )
        n_files, n_links = verify_archive(arc)
        print(
            f"package_sdk: wrote {arc.name} ({arc.stat().st_size} B, "
            f"{n_files} files, {n_links} symlinks, sha256={digest})"
        )
        print(f"package_sdk: wrote {side.name}")
        return 0
    except SdkPackageError as exc:
        print(f"package_sdk: ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
