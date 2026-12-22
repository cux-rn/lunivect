#!/usr/bin/env python3
"""Third-party dependencies: verify, import and licence notices (task T1-DEP-01).

Usage:
  python tools/deps/deps.py verify [--root DIR]
  python tools/deps/deps.py import NAME [--root DIR]      (network: the pinned tag's trees and declared files)
  python tools/deps/deps.py notices --out FILE [--root DIR]
  python tools/deps/deps.py sbom --out FILE [--modules LIST] [--version VER] [--root DIR]

third_party/MANIFEST.json lists every dependency: upstream, tag and commit, SPDX licence,
licence files, the modules that use it, the upstream files taken ("files": glob patterns) and
"tree_sha256". third_party/<dir>/ holds exactly those files, unmodified.

tree_sha256 is the SHA-256 of a sha256sum-style listing: one line "<sha256 of file>  <path>\\n"
per file under third_party/<dir>/, sorted by path ('/' separators, byte order). To reproduce it
(-t keeps the two-space separator; Windows builds of sha256sum otherwise print " *"):
    cd third_party/<dir> && find . -type f | sed 's|^\\./||' | LC_ALL=C sort | xargs sha256sum -t | sha256sum -t

verify  fails if a dependency directory differs from its tree_sha256, holds files outside its
        declared set, misses a licence file, or if third_party/ holds anything undeclared
        (directories must be dependencies; top-level files must be listed in "own_files").
import  re-creates third_party/<dir>/ from the pinned tag: it checks that the tag resolves to the
        pinned commit and copies the files as stored in git (raw blobs, so local line-ending
        settings cannot change them), then updates tree_sha256. Review the diff before committing.
        It clones without file contents (--filter=blob:none) and then fetches only the declared
        files; git checks every object against its id, and the ids come from the pinned commit.
notices writes THIRD_PARTY_NOTICES.txt from the manifest and the licence files.
SPDX-License-Identifier: MIT
"""
import argparse
import fnmatch
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

MANIFEST = "third_party/MANIFEST.json"
REQUIRED = ("name", "dir", "version", "upstream", "tag", "commit", "spdx", "license_files", "modules", "files",
            "tree_sha256")
SHARED_NOTICE_REQUIRED = ("name", "upstream", "spdx", "file", "sha256")
PATCH_REQUIRED = ("file", "dep", "target", "sha256", "reason", "altered_source_notice")


def _load_apply_patch():
    here = str(pathlib.Path(__file__).resolve().parent)
    if here not in sys.path:
        sys.path.insert(0, here)
    import apply_patch  # noqa: E402
    return apply_patch


def _is_safe_rel(path_str):
    if not isinstance(path_str, str) or not path_str or "\\" in path_str or path_str.startswith("/"):
        return False
    parts = path_str.split("/")
    return all(p not in ("", ".", "..") for p in parts)


class DepsError(Exception):
    pass


def load(root):
    path = root / MANIFEST
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise DepsError(f"{MANIFEST}: unreadable ({e})")
    names, dirs = set(), set()
    for d in data.get("dependencies", []):
        missing = [k for k in REQUIRED if k not in d]
        if missing:
            raise DepsError(f"{MANIFEST}: {d.get('name', '?')} lacks {', '.join(missing)}")
        if d["name"] in names or d["dir"] in dirs:
            raise DepsError(f"{MANIFEST}: {d['name']} ({d['dir']}) is listed twice")
        if not d["dir"] or "/" in d["dir"] or "\\" in d["dir"] or d["dir"].startswith("."):
            raise DepsError(f"{MANIFEST}: {d['name']}: bad dir {d['dir']!r}")
        names.add(d["name"])
        dirs.add(d["dir"])
    sn_names = set()
    for s in data.get("shared_notices", []):
        missing = [k for k in SHARED_NOTICE_REQUIRED if k not in s]
        if missing:
            raise DepsError(f"{MANIFEST}: shared_notice {s.get('name', '?')} lacks {', '.join(missing)}")
        if s["name"] in sn_names:
            raise DepsError(f"{MANIFEST}: shared_notice {s['name']} is listed twice")
        if not s["file"] or "/" in s["file"] or "\\" in s["file"] or s["file"].startswith("."):
            raise DepsError(f"{MANIFEST}: shared_notice {s['name']}: bad file {s['file']!r}")
        applies = s.get("applies_to_dirs", [])
        if not isinstance(applies, list) or not all(isinstance(x, str) for x in applies):
            raise DepsError(f"{MANIFEST}: shared_notice {s['name']}: bad applies_to_dirs {applies!r}")
        sn_names.add(s["name"])
    patch_files = set()
    for p in data.get("patches", []):
        missing = [k for k in PATCH_REQUIRED if k not in p]
        if missing:
            raise DepsError(f"{MANIFEST}: patch {p.get('file', '?')} lacks {', '.join(missing)}")
        for k in PATCH_REQUIRED:
            if not isinstance(p[k], str) or not p[k]:
                raise DepsError(f"{MANIFEST}: patch {p.get('file', '?')}: {k} must be a non-empty string")
        if not _is_safe_rel(p["file"]) or not p["file"].startswith("patches/"):
            raise DepsError(f"{MANIFEST}: patch {p['file']!r}: must be a relative path under patches/")
        if not p["dep"] or "/" in p["dep"] or "\\" in p["dep"] or p["dep"].startswith("."):
            raise DepsError(f"{MANIFEST}: patch {p['file']}: bad dep {p['dep']!r}")
        if not _is_safe_rel(p["target"]):
            raise DepsError(f"{MANIFEST}: patch {p['file']}: bad target {p['target']!r}")
        if p["file"] in patch_files:
            raise DepsError(f"{MANIFEST}: patch {p['file']} is listed twice")
        patch_files.add(p["file"])
    return data


def find(data, name):
    for d in data.get("dependencies", []):
        if d["name"].lower() == name.lower() or d["dir"] == name:
            return d
    raise DepsError(f"{MANIFEST}: no dependency named {name}")


def tree_files(directory):
    return sorted(p.relative_to(directory).as_posix() for p in directory.rglob("*") if p.is_file())


def listing_hash(entries):
    """entries: [(relative path, file bytes)] -> tree_sha256."""
    lines = "".join(f"{hashlib.sha256(data).hexdigest()}  {rel}\n" for rel, data in sorted(entries))
    return hashlib.sha256(lines.encode("utf-8")).hexdigest()


def tree_hash(directory):
    return listing_hash([(rel, (directory / rel).read_bytes()) for rel in tree_files(directory)])


def declared(path, patterns):
    return any(fnmatch.fnmatchcase(path, p) for p in patterns)


def verify(root):
    data = load(root)
    tp = root / "third_party"
    errors = []
    own = set(data.get("own_files", []))
    deps = {d["dir"]: d for d in data.get("dependencies", [])}
    ignored = git_ignored(root)
    for entry in sorted(tp.iterdir()):
        if entry.is_dir():
            if entry.name == "patches":
                continue
            if entry.name not in deps:
                errors.append(f"third_party/{entry.name}/ is not a dependency in {MANIFEST}")
        elif entry.name not in own:
            errors.append(f"third_party/{entry.name} is not listed in own_files of {MANIFEST}")
    for name in sorted(own):
        if not (tp / name).is_file():
            errors.append(f"third_party/{name} is listed in own_files but missing")
    for d in data.get("dependencies", []):
        base = tp / d["dir"]
        if not base.is_dir():
            errors.append(f"third_party/{d['dir']}/ ({d['name']}) is missing")
            continue
        for lic in d["license_files"]:
            if not (base / lic).is_file():
                errors.append(f"third_party/{d['dir']}/{lic}: licence file of {d['name']} is missing")
        for entry in d.get("notice_files", []):
            path, lines = notice_entry(entry)
            if not (base / path).is_file():
                errors.append(f"third_party/{d['dir']}/{path}: notice file of {d['name']} is missing")
            elif lines and lines[1] > len((base / path).read_bytes().split(b"\n")):
                errors.append(f"third_party/{d['dir']}/{path}: notice lines {lines} are past the end of the file")
        stray = [f for f in tree_files(base) if not declared(f, d["files"])]
        if stray:
            errors.append(f"third_party/{d['dir']}/: files outside the declared set: {', '.join(stray[:5])}")
        hidden = [p for p in ignored if p.startswith(f"third_party/{d['dir']}/")]
        if hidden:
            errors.append(f"third_party/{d['dir']}/: {len(hidden)} file(s) are ignored by git and would not be "
                          f"committed (an upstream .gitignore?): {', '.join(hidden[:5])}. Add them with 'git add -f'")
        got = tree_hash(base)
        if got != d["tree_sha256"]:
            errors.append(f"third_party/{d['dir']}/: tree_sha256 is {got} but {MANIFEST} says {d['tree_sha256']}. "
                          f"Upstream code must stay unmodified; dependency updates go through "
                          f"'deps.py import' in their own PR")
    for s in data.get("shared_notices", []):
        if s["file"] not in own:
            errors.append(f"third_party/{s['file']}: shared notice of {s['name']} must be listed in own_files")
        for ad in s.get("applies_to_dirs", []):
            if ad not in deps:
                errors.append(f"shared_notices/{s['name']}: applies_to_dirs references unknown dependency '{ad}'")
        fpath = tp / s["file"]
        if not fpath.is_file():
            errors.append(f"third_party/{s['file']}: shared notice file of {s['name']} is missing")
        else:
            got = hashlib.sha256(fpath.read_bytes()).hexdigest()
            if got != s["sha256"]:
                errors.append(f"third_party/{s['file']}: sha256 is {got} but {MANIFEST} says {s['sha256']}")
    declared_patches = {p["file"] for p in data.get("patches", [])}
    patches_dir = tp / "patches"
    if patches_dir.is_dir():
        for rel in tree_files(patches_dir):
            full_rel = f"patches/{rel}"
            if full_rel not in declared_patches:
                errors.append(f"third_party/{full_rel} is not declared in patches of {MANIFEST}")
        hidden_p = [p for p in ignored if p.startswith("third_party/patches/")]
        if hidden_p:
            errors.append(f"third_party/patches/: {len(hidden_p)} file(s) are ignored by git: "
                          f"{', '.join(hidden_p[:5])}. Add them with 'git add -f'")
    patch_bufs = {}
    ap_mod = _load_apply_patch() if data.get("patches") else None
    for p in data.get("patches", []):
        ppath = tp / p["file"]
        if not ppath.is_file():
            errors.append(f"third_party/{p['file']}: patch file is missing")
            continue
        pbytes = ppath.read_bytes()
        got = hashlib.sha256(pbytes).hexdigest()
        if got != p["sha256"]:
            errors.append(f"third_party/{p['file']}: sha256 is {got} but {MANIFEST} says {p['sha256']}")
        if p["dep"] not in deps:
            errors.append(f"third_party/{p['file']}: references unknown dependency '{p['dep']}'")
            continue
        key = (p["dep"], p["target"])
        tpath = tp / p["dep"] / p["target"]
        if key not in patch_bufs:
            if not tpath.is_file():
                errors.append(f"third_party/{p['file']}: target third_party/{p['dep']}/{p['target']} is missing")
                continue
            patch_bufs[key] = tpath.read_bytes()
        try:
            patch_bufs[key] = ap_mod.apply_unified_diff(patch_bufs[key], pbytes.decode("utf-8"))
        except (ValueError, UnicodeDecodeError) as e:
            errors.append(f"third_party/{p['file']}: dry-run apply failed on "
                          f"third_party/{p['dep']}/{p['target']}: {e}")
    return errors


def git_ignored(root):
    """Untracked files under third_party/ that git ignores, as repository-relative paths.

    A vendored tree can carry its own .gitignore (SDL ignores *.hlsl next to its shaders), so
    the files exist on disk and the tree hash matches locally, yet a commit leaves them out and
    every clean checkout fails verify. Returns [] outside a git work tree rooted at `root`."""
    if not shutil.which("git"):
        return []
    top = subprocess.run(["git", "rev-parse", "--show-toplevel"], cwd=root, capture_output=True, text=True)
    if top.returncode != 0 or pathlib.Path(top.stdout.strip()).resolve() != pathlib.Path(root).resolve():
        return []
    res = subprocess.run(["git", "ls-files", "-z", "--others", "--ignored", "--exclude-standard", "--", "third_party"],
                         cwd=root, capture_output=True)
    if res.returncode != 0:
        return []
    return sorted(p for p in res.stdout.decode("utf-8", "replace").split("\0") if p)


def git(args, cwd=None, binary=False, stdin=None):
    res = subprocess.run(["git", *args], cwd=cwd, capture_output=True, input=stdin, text=not binary)
    if res.returncode != 0:
        err = res.stderr if not binary else res.stderr.decode("utf-8", "replace")
        raise DepsError(f"git {' '.join(args)} failed: {err.strip()}")
    return res.stdout


def fetch_missing_blobs(repo, blobs):
    """Fetch, in one request, those of `blobs` that a --filter=blob:none clone does not have.

    Such a clone has the commit and its trees but no file contents, so an import downloads only
    the files it takes, not the upstream's tests and test fonts (HarfBuzz: ~100 MB). This is the
    request git's own lazy fetch makes, but for all files at once instead of one per file. A
    server that ignores the filter sends everything with the clone, and nothing is missing."""
    listing = git(["rev-list", "--objects", "--missing=print", "HEAD"], cwd=repo)
    missing = {line[1:].strip() for line in listing.splitlines() if line.startswith("?")}
    want = sorted(set(blobs) & missing)
    if want:
        git(["-c", "fetch.negotiationAlgorithm=noop", "fetch", "--quiet", "--no-tags", "--no-write-fetch-head",
             "--recurse-submodules=no", "--filter=blob:none", "--stdin", "origin"],
            cwd=repo, binary=True, stdin="".join(f"{oid}\n" for oid in want).encode("ascii"))  # bytes: no \r\n


def read_blobs(repo, paths_and_ids):
    """Raw blob contents via one `git cat-file --batch`: {path: bytes}."""
    request = "".join(f"{blob}\n" for _, blob in paths_and_ids).encode("ascii")
    out = git(["cat-file", "--batch"], cwd=repo, binary=True, stdin=request)
    result, pos = {}, 0
    for path, blob in paths_and_ids:
        header_end = out.index(b"\n", pos)
        oid, kind, size = out[pos:header_end].decode("ascii").split()
        if oid != blob or kind != "blob":
            raise DepsError(f"unexpected git object for {path}: {kind} {oid}")
        start = header_end + 1
        result[path] = out[start:start + int(size)]
        pos = start + int(size) + 1   # contents are followed by a newline
    return result


def import_dep(root, name):
    data = load(root)
    d = find(data, name)
    with tempfile.TemporaryDirectory() as tmp:
        repo = pathlib.Path(tmp) / "src"
        if d["tag"] == d["commit"]:
            repo.mkdir(parents=True, exist_ok=True)
            print(f"deps: fetching {d['upstream']} at commit {d['commit']}", flush=True)
            git(["init", "-q"], cwd=repo)
            git(["remote", "add", "origin", d["upstream"]], cwd=repo)
            git(["fetch", "--quiet", "--depth", "1", "--filter=blob:none", "--no-tags", "origin", d["commit"]],
                cwd=repo)
            git(["update-ref", "HEAD", "FETCH_HEAD"], cwd=repo)
        else:
            print(f"deps: cloning {d['upstream']} at {d['tag']}", flush=True)
            git(["-c", "advice.detachedHead=false", "clone", "--quiet", "--depth", "1", "--filter=blob:none",
                 "--no-checkout", "--branch", d["tag"], d["upstream"], str(repo)])
        head = git(["rev-parse", "HEAD"], cwd=repo).strip()
        if head != d["commit"]:
            raise DepsError(f"{d['name']}: tag {d['tag']} is commit {head}, but {MANIFEST} pins {d['commit']}")
        entries = []
        for line in git(["ls-tree", "-r", "--full-tree", "HEAD"], cwd=repo).splitlines():
            meta, path = line.split("\t", 1)
            mode, kind, blob = meta.split()
            if kind == "blob" and declared(path, d["files"]):
                if mode == "120000":
                    raise DepsError(f"{d['name']}: {path} is a symbolic link; vendor its target instead")
                entries.append((path, blob))
        if not entries:
            raise DepsError(f"{d['name']}: no upstream file matches {d['files']}")
        fetch_missing_blobs(repo, [blob for _, blob in entries])
        blobs = read_blobs(repo, entries)
    for lic in d["license_files"]:
        if lic not in blobs:
            raise DepsError(f"{d['name']}: licence file {lic} is not among the declared files")
    dest = root / "third_party" / d["dir"]
    if dest.exists():
        for old in sorted(dest.rglob("*"), reverse=True):
            old.unlink() if old.is_file() else old.rmdir()
    for path, content in blobs.items():
        target = dest / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content)
    d["tree_sha256"] = tree_hash(dest)
    (root / MANIFEST).write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    print(f"deps: {d['name']} {d['version']}: {len(blobs)} files, tree_sha256 {d['tree_sha256']}")


def notices(root, dirs=None):
    """The notices text; `dirs` (a set of third_party/ directory names) limits it to those
    dependencies, e.g. for a distribution that ships only some of them (tools/amalgamate)."""
    data = load(root)
    tp = root / "third_party"
    out = ["THIRD-PARTY SOFTWARE NOTICES", "",
           "Lunivect is licensed under the MIT License (LICENSE). It includes the third-party",
           "components below, each under its own licence.",
           "Generated by tools/deps/deps.py from third_party/MANIFEST.json; do not edit.", ""]
    for d in sorted(data.get("dependencies", []), key=lambda d: d["name"].lower()):
        if dirs is not None and d["dir"] not in dirs:
            continue
        licence = d["spdx"] + (f", used under {d['license_choice']}" if d.get("license_choice") else "")
        out += ["=" * 78, f"{d['name']} {d['version']}",
                f"Upstream: {d['upstream']} (tag {d['tag']}, commit {d['commit']})",
                f"Licence: {licence}", f"Used by: {', '.join(d['modules'])}", ""]
        for entry in d.get("notice_files", d["license_files"]):
            path, lines = notice_entry(entry)
            text = (tp / d["dir"] / path).read_bytes().decode("utf-8").replace("\r\n", "\n").rstrip("\n")
            if lines:
                text = "\n".join(text.split("\n")[lines[0] - 1:lines[1]])
                out += [f"--- {path}, lines {lines[0]}-{lines[1]} ---", text, ""]
            else:
                out += [f"--- {path} ---", text, ""]
    for s in sorted(data.get("shared_notices", []), key=lambda x: x["name"].lower()):
        applies = s.get("applies_to_dirs", [])
        if dirs is not None and applies and not (set(applies) & set(dirs)):
            continue
        title = f"{s['name']} {s['version']}" if s.get("version") else s["name"]
        out += ["=" * 78, title,
                f"Upstream: {s['upstream']}",
                f"Licence: {s['spdx']}"]
        if s.get("used_by"):
            out.append(f"Used by: {s['used_by']}")
        text = (tp / s["file"]).read_bytes().decode("utf-8").replace("\r\n", "\n").rstrip("\n")
        out += ["", f"--- {s['file']} ---", text, ""]
    active_patches = [p for p in data.get("patches", []) if dirs is None or p["dep"] in dirs]
    if active_patches:
        out += ["=" * 78, "PATCHES APPLIED AT BUILD TIME", ""]
        for p in sorted(active_patches, key=lambda x: x["file"]):
            out += [f"- {p['file']} (applies to third_party/{p['dep']}/{p['target']})",
                    f"  SHA-256: {p['sha256']}",
                    f"  Reason: {p['reason']}",
                    f"  Notice: {p['altered_source_notice']}", ""]
    return "\n".join(out) + "\n"


def _project_version(root):
    import re
    cm = root / "CMakeLists.txt"
    if cm.is_file():
        m = re.search(r"project\(Lunivect\s+VERSION\s+([0-9.]+)", cm.read_text(encoding="utf-8"))
        if m:
            return m.group(1)
    return "0.0.0"


def _spdx_id(name):
    import re
    return "SPDXRef-" + re.sub(r"[^A-Za-z0-9.-]+", "-", name).strip("-")


def sbom(root, modules=None, version=None):
    """Deterministic SPDX 2.3 JSON SBOM derived from third_party/MANIFEST.json (ADR-0018 §4.3).

    `modules`: optional iterable of enabled module names (e.g. ['core', 'gpu', 'ui']).
    When provided, only dependencies whose MANIFEST `modules` match at least one enabled module
    are included (e.g. omitting 'media' excludes dav1d/opus/vorbis/ogg/dr_libs).
    """
    data = load(root)
    ver = version or _project_version(root)
    mod_set = {m.strip().lower() for m in modules if m.strip()} if modules is not None else None
    deps_selected = []
    for d in sorted(data.get("dependencies", []), key=lambda x: x["name"].lower()):
        dep_mods = {m.split()[0].lower() for m in d.get("modules", [])}
        if mod_set is not None:
            if not (dep_mods & mod_set):
                continue
        else:
            # Default runtime SBOM omits test-only font fixtures unless 'tests' is explicitly requested.
            if dep_mods == {"tests"}:
                continue
        deps_selected.append(d)

    selected_dirs = {d["dir"] for d in deps_selected}
    packages = [{
        "SPDXID": "SPDXRef-Package-Lunivect",
        "name": "Lunivect",
        "versionInfo": ver,
        "downloadLocation": "https://github.com/cux-rn/lunivect",
        "filesAnalyzed": False,
        "licenseConcluded": "MIT",
        "licenseDeclared": "MIT",
        "copyrightText": "Copyright (c) 2026 cux-rn",
    }]
    relationships = [{
        "spdxElementId": "SPDXRef-DOCUMENT",
        "relationshipType": "DESCRIBES",
        "relatedSpdxElement": "SPDXRef-Package-Lunivect",
    }]

    for d in deps_selected:
        pkg_id = _spdx_id("Package-" + d["dir"])
        lic_concluded = d["spdx"]
        if d.get("license_choice") and d["license_choice"] in ("MIT", "FTL", "MIT-0", "Apache-2.0", "BSD-3-Clause"):
            lic_concluded = d["license_choice"]
        dl_url = d["upstream"]
        if not dl_url.startswith("git+"):
            dl_url = f"git+{dl_url}"
        pkg = {
            "SPDXID": pkg_id,
            "name": d["name"],
            "versionInfo": d["version"],
            "downloadLocation": f"{dl_url}@{d['commit']}",
            "filesAnalyzed": False,
            "licenseConcluded": lic_concluded,
            "licenseDeclared": d["spdx"],
            "copyrightText": "NOASSERTION",
            "comment": (
                f"third_party/{d['dir']} (tag {d['tag']}, tree_sha256={d['tree_sha256']}); "
                f"used by: {', '.join(d['modules'])}"
            ),
        }
        packages.append(pkg)
        relationships.append({
            "spdxElementId": "SPDXRef-Package-Lunivect",
            "relationshipType": "DEPENDS_ON",
            "relatedSpdxElement": pkg_id,
        })

    for s in sorted(data.get("shared_notices", []), key=lambda x: x["name"].lower()):
        applies = s.get("applies_to_dirs", [])
        if applies and not (set(applies) & selected_dirs):
            continue
        pkg_id = _spdx_id("Notice-" + s["file"])
        packages.append({
            "SPDXID": pkg_id,
            "name": s["name"],
            "versionInfo": s.get("version", "NOASSERTION"),
            "downloadLocation": s["upstream"],
            "filesAnalyzed": False,
            "checksums": [{"algorithm": "SHA256", "checksumValue": s["sha256"]}],
            "licenseConcluded": s["spdx"],
            "licenseDeclared": s["spdx"],
            "copyrightText": "NOASSERTION",
            "comment": s.get("used_by", ""),
        })
        relationships.append({
            "spdxElementId": "SPDXRef-Package-Lunivect",
            "relationshipType": "DEPENDS_ON",
            "relatedSpdxElement": pkg_id,
        })

    doc_slug = "all" if mod_set is None else "-".join(sorted(mod_set))
    doc = {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"Lunivect-{ver}-{doc_slug}",
        "documentNamespace": f"https://github.com/cux-rn/lunivect/spdx/{ver}/{doc_slug}",
        "creationInfo": {
            "created": "1970-01-01T00:00:00Z",
            "creators": ["Tool: Lunivect-deps.py"],
        },
        "packages": packages,
        "relationships": relationships,
    }
    return json.dumps(doc, indent=2, ensure_ascii=False) + "\n"


def notice_entry(entry):
    """A notice_files entry: a file path, or {"file": path, "lines": [first, last]} (1-based,
    inclusive) for a notice that sits in a source file's header comment. -> (path, lines or None)"""
    if isinstance(entry, str):
        return entry, None
    lines = entry.get("lines")
    if not isinstance(entry.get("file"), str) or not (isinstance(lines, list) and len(lines) == 2 and
                                                       all(isinstance(n, int) for n in lines) and
                                                       1 <= lines[0] <= lines[1]):
        raise DepsError(f"{MANIFEST}: bad notice_files entry {entry!r}")
    return entry["file"], lines


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(pathlib.Path(__file__).resolve().parents[2]), help="repository root")
    sub = ap.add_subparsers(dest="command", required=True)
    sub.add_parser("verify", help="check third_party/ against the manifest")
    imp = sub.add_parser("import", help="re-create a dependency from its pinned tag (network)")
    imp.add_argument("name")
    nt = sub.add_parser("notices", help="write THIRD_PARTY_NOTICES.txt")
    nt.add_argument("--out", required=True)
    sb = sub.add_parser("sbom", help="write deterministic SPDX 2.3 SBOM JSON (ADR-0018)")
    sb.add_argument("--out", required=True)
    sb.add_argument("--modules", default="all", help="comma-separated enabled modules, or 'all' (runtime deps)")
    sb.add_argument("--version", default=None, help="override Lunivect version in SBOM")
    args = ap.parse_args(argv)
    root = pathlib.Path(args.root).resolve()
    try:
        if args.command == "verify":
            errors = verify(root)
            for e in errors:
                print(f"deps: {e}", file=sys.stderr)
            if errors:
                return 1
            print(f"deps: third_party/ matches {MANIFEST}")
        elif args.command == "import":
            import_dep(root, args.name)
        elif args.command == "notices":
            out = pathlib.Path(args.out)
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(notices(root).encode("utf-8"))
            print(f"deps: wrote {out}")
        elif args.command == "sbom":
            mods = None if args.modules.strip().lower() == "all" else [m for m in args.modules.split(",") if m.strip()]
            out = pathlib.Path(args.out)
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(sbom(root, modules=mods, version=args.version).encode("utf-8"))
            print(f"deps: wrote {out}")
    except (DepsError, OSError, UnicodeDecodeError) as e:
        print(f"deps: error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
