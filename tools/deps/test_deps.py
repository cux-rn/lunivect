#!/usr/bin/env python3
"""Self-test for tools/deps/deps.py: every verify rule catches a deliberate violation, the hash
matches its documented definition, notices are deterministic, and import works end to end
against a local git repository (no network).

Run: python tools/deps/test_deps.py      (CI runs it in the "Repository checks" job)
SPDX-License-Identifier: MIT
"""
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import deps  # noqa: E402

LICENSE = b"Copyright (c) 2026 Example\r\n\r\nPermission is hereby granted...\r\n"   # CRLF kept as-is


class Tree:
    """A repository root with one vendored dependency 'lib' and one own file."""

    def __init__(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self._tmp.name)
        self.write("third_party/lib/LICENSE", LICENSE)
        self.write("third_party/lib/src/lib.c", b"int lib(void) { return 1; }\n")
        self.write("third_party/CMakeLists.txt", b"# ours\n")
        self.manifest = {
            "own_files": ["MANIFEST.json", "CMakeLists.txt"],
            "dependencies": [{
                "name": "Lib", "dir": "lib", "version": "1.0", "upstream": "https://example.invalid/lib",
                "tag": "v1.0", "commit": "0" * 40, "spdx": "MIT", "license_files": ["LICENSE"],
                "modules": ["core"], "files": ["LICENSE", "src/*.c"],
                "tree_sha256": deps.tree_hash(self.root / "third_party" / "lib")}]}
        self.save()

    def write(self, rel, data):
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        return p

    def save(self):
        self.write(deps.MANIFEST, json.dumps(self.manifest, indent=2).encode())

    def close(self):
        self._tmp.cleanup()


class VerifyTest(unittest.TestCase):
    def setUp(self):
        self.t = Tree()

    def tearDown(self):
        self.t.close()

    def assertFlags(self, fragment):
        errs = deps.verify(self.t.root)
        self.assertTrue(any(fragment in e for e in errs), f"expected '{fragment}' in {errs}")

    def test_clean_tree_passes(self):
        self.assertEqual(deps.verify(self.t.root), [])

    def test_modified_file(self):
        self.t.write("third_party/lib/src/lib.c", b"int lib(void) { return 2; }\n")
        self.assertFlags("third_party/lib/: tree_sha256 is")

    def test_line_endings_change_the_hash(self):
        self.t.write("third_party/lib/LICENSE", LICENSE.replace(b"\r\n", b"\n"))
        self.assertFlags("tree_sha256 is")

    def test_added_file(self):
        self.t.write("third_party/lib/src/extra.c", b"\n")
        self.assertFlags("tree_sha256 is")
        self.t.write("third_party/lib/notes.txt", b"\n")
        self.assertFlags("files outside the declared set: notes.txt")

    def test_removed_file(self):
        (self.t.root / "third_party/lib/src/lib.c").unlink()
        self.assertFlags("tree_sha256 is")

    def test_missing_licence(self):
        (self.t.root / "third_party/lib/LICENSE").unlink()
        self.assertFlags("LICENSE: licence file of Lib is missing")

    def test_undeclared_directory_and_file(self):
        self.t.write("third_party/other/x.c", b"\n")
        self.assertFlags("third_party/other/ is not a dependency")
        self.t.write("third_party/glue.c", b"\n")
        self.assertFlags("third_party/glue.c is not listed in own_files")

    def test_missing_dependency_and_own_file(self):
        shutil.rmtree(self.t.root / "third_party/lib")
        self.assertFlags("third_party/lib/ (Lib) is missing")
        (self.t.root / "third_party/CMakeLists.txt").unlink()
        self.assertFlags("third_party/CMakeLists.txt is listed in own_files but missing")

    def test_manifest_errors(self):
        del self.t.manifest["dependencies"][0]["commit"]
        self.t.save()
        with self.assertRaises(deps.DepsError) as cm:
            deps.verify(self.t.root)
        self.assertIn("Lib lacks commit", str(cm.exception))
        self.t.manifest["dependencies"][0]["commit"] = "0" * 40
        self.t.manifest["dependencies"][0]["dir"] = "../x"
        self.t.save()
        with self.assertRaises(deps.DepsError):
            deps.verify(self.t.root)

    def test_hash_definition(self):
        """tree_sha256 = sha256 of 'sha256sum -t' lines sorted by path."""
        base = self.t.root / "third_party/lib"
        lines = "".join(f"{hashlib.sha256((base / rel).read_bytes()).hexdigest()}  {rel}\n"
                        for rel in sorted(["LICENSE", "src/lib.c"]))
        self.assertEqual(deps.tree_hash(base), hashlib.sha256(lines.encode()).hexdigest())

    def test_notices(self):
        text = deps.notices(self.t.root)
        self.assertIn("Lib 1.0", text)
        self.assertIn("Permission is hereby granted...\n", text)     # CRLF in the licence becomes LF
        self.assertNotIn("\r", text)
        self.assertEqual(text, deps.notices(self.t.root))

    def test_notice_excerpt(self):
        """A notice in a source file's header comment is taken by line range."""
        self.t.write("third_party/lib/src/lib.c", b"/*\n * Copyright 2001 Someone\n * Permission granted.\n */\nint x;\n")
        d = self.t.manifest["dependencies"][0]
        d["tree_sha256"] = deps.tree_hash(self.t.root / "third_party/lib")
        d["notice_files"] = ["LICENSE", {"file": "src/lib.c", "lines": [2, 3]}]
        self.t.save()
        self.assertEqual(deps.verify(self.t.root), [])
        text = deps.notices(self.t.root)
        self.assertIn("--- src/lib.c, lines 2-3 ---\n * Copyright 2001 Someone\n * Permission granted.\n\n", text)
        self.assertNotIn("int x;", text)

        d["notice_files"] = [{"file": "src/lib.c", "lines": [2, 99]}]
        self.t.save()
        self.assertFlags("notice lines [2, 99] are past the end of the file")
        d["notice_files"] = [{"file": "src/gone.c", "lines": [1, 1]}]
        self.t.save()
        self.assertFlags("src/gone.c: notice file of Lib is missing")
        d["notice_files"] = [{"file": "src/lib.c", "lines": [3, 2]}]
        self.t.save()
        with self.assertRaises(deps.DepsError):
            deps.verify(self.t.root)

    def test_shared_notices_verify_and_filter(self):
        notice_bytes = b"UNICODE LICENSE V3\nCopyright Unicode.\n"
        self.t.write("third_party/SHARED.txt", notice_bytes)
        sha = hashlib.sha256(notice_bytes).hexdigest()
        self.t.manifest["own_files"].append("SHARED.txt")
        self.t.manifest["shared_notices"] = [{
            "name": "Unicode Data",
            "version": "17.0",
            "upstream": "https://www.unicode.org/license.txt",
            "spdx": "Unicode-3.0",
            "file": "SHARED.txt",
            "sha256": sha,
            "applies_to_dirs": ["lib"],
            "used_by": "Lib tables",
        }]
        self.t.save()
        self.assertEqual(deps.verify(self.t.root), [])

        # Included in full notices and when 'lib' is in dirs; omitted when 'lib' is absent.
        full_txt = deps.notices(self.t.root)
        self.assertIn("Unicode Data 17.0", full_txt)
        self.assertIn("UNICODE LICENSE V3", full_txt)
        self.assertIn("Unicode Data 17.0", deps.notices(self.t.root, dirs={"lib"}))
        self.assertNotIn("Unicode Data 17.0", deps.notices(self.t.root, dirs={"other"}))

        # Tampering with file fails verify.
        self.t.write("third_party/SHARED.txt", b"tampered\n")
        self.assertFlags("third_party/SHARED.txt: sha256 is")
        self.t.write("third_party/SHARED.txt", notice_bytes)

        # Unknown applies_to_dirs fails verify.
        self.t.manifest["shared_notices"][0]["applies_to_dirs"] = ["missing_dep"]
        self.t.save()
        self.assertFlags("unknown dependency 'missing_dep'")
        self.t.manifest["shared_notices"][0]["applies_to_dirs"] = ["lib"]

        # Not listed in own_files fails verify.
        self.t.manifest["own_files"].remove("SHARED.txt")
        self.t.save()
        self.assertFlags("must be listed in own_files")

    def test_sbom_deterministic_and_module_filtered(self):
        self.t.write("third_party/med/LICENSE", LICENSE)
        self.t.write("third_party/med/m.c", b"int m(void) { return 0; }\n")
        self.t.manifest["dependencies"].append({
            "name": "Med", "dir": "med", "version": "2.0", "upstream": "https://example.invalid/med",
            "tag": "v2.0", "commit": "1" * 40, "spdx": "BSD-2-Clause", "license_files": ["LICENSE"],
            "modules": ["media (decoder)"], "files": ["LICENSE", "m.c"],
            "tree_sha256": deps.tree_hash(self.t.root / "third_party" / "med"),
        })
        self.t.save()

        s1 = deps.sbom(self.t.root, modules=["core"], version="1.0.0")
        s2 = deps.sbom(self.t.root, modules=["core"], version="1.0.0")
        self.assertEqual(s1, s2)
        doc = json.loads(s1)
        self.assertEqual(doc["spdxVersion"], "SPDX-2.3")
        names = [p["name"] for p in doc["packages"]]
        self.assertIn("Lunivect", names)
        self.assertIn("Lib", names)
        self.assertNotIn("Med", names)

        doc_all = json.loads(deps.sbom(self.t.root, modules=None, version="1.0.0"))
        self.assertIn("Med", [p["name"] for p in doc_all["packages"]])
        med_pkg = next(p for p in doc_all["packages"] if p["name"] == "Med")
        self.assertEqual(med_pkg["downloadLocation"], "git+https://example.invalid/med@" + "1" * 40)
        self.assertNotIn("checksums", med_pkg)
        self.assertIn("tree_sha256=", med_pkg["comment"])

    def test_patches_verify_dry_run_and_notices(self):
        patch_text = (
            "--- a/src/lib.c\n"
            "+++ b/src/lib.c\n"
            "@@ -1 +1,2 @@\n"
            "-int lib(void) { return 1; }\n"
            "+/* Altered by test */\n"
            "+int lib(void) { return 0; }\n"
        ).encode("utf-8")
        self.t.write("third_party/patches/lib-zero.patch", patch_text)
        sha = hashlib.sha256(patch_text).hexdigest()
        self.t.manifest["patches"] = [{
            "file": "patches/lib-zero.patch",
            "dep": "lib",
            "target": "src/lib.c",
            "sha256": sha,
            "reason": "test reason",
            "altered_source_notice": "Altered source version of lib src/lib.c",
        }]
        self.t.save()
        self.assertEqual(deps.verify(self.t.root), [])
        # Upstream file on disk stays untouched after dry-run verify.
        self.assertEqual((self.t.root / "third_party/lib/src/lib.c").read_bytes(),
                         b"int lib(void) { return 1; }\n")

        # Notices include the patch section when 'lib' is selected, omit when absent.
        full_txt = deps.notices(self.t.root)
        self.assertIn("PATCHES APPLIED AT BUILD TIME", full_txt)
        self.assertIn("patches/lib-zero.patch", full_txt)
        self.assertIn("Altered source version of lib src/lib.c", full_txt)
        self.assertNotIn("PATCHES APPLIED AT BUILD TIME", deps.notices(self.t.root, dirs={"other"}))

        # Undeclared file under third_party/patches/ fails verify.
        self.t.write("third_party/patches/extra.patch", b"")
        self.assertFlags("third_party/patches/extra.patch is not declared in patches")
        (self.t.root / "third_party/patches/extra.patch").unlink()

        # Tampered patch SHA-256 fails verify.
        self.t.write("third_party/patches/lib-zero.patch", patch_text + b"\n")
        self.assertFlags("third_party/patches/lib-zero.patch: sha256 is")
        self.t.write("third_party/patches/lib-zero.patch", patch_text)

        # Mismatched context fails dry-run apply.
        bad_patch = patch_text.replace(b"return 1;", b"return 9;")
        self.t.write("third_party/patches/lib-zero.patch", bad_patch)
        self.t.manifest["patches"][0]["sha256"] = hashlib.sha256(bad_patch).hexdigest()
        self.t.save()
        self.assertFlags("dry-run apply failed")

        # Unknown dep fails verify.
        self.t.write("third_party/patches/lib-zero.patch", patch_text)
        self.t.manifest["patches"][0]["sha256"] = sha
        self.t.manifest["patches"][0]["dep"] = "nope"
        self.t.save()
        self.assertFlags("references unknown dependency 'nope'")

        # Unsafe path rejected by load().
        self.t.manifest["patches"][0]["dep"] = "lib"
        self.t.manifest["patches"][0]["file"] = "patches/../evil.patch"
        self.t.save()
        with self.assertRaises(deps.DepsError):
            deps.verify(self.t.root)

        # apply_patch.copy_and_patch applies cleanly without modifying source and honors stamp.
        self.t.manifest["patches"][0]["file"] = "patches/lib-zero.patch"
        self.t.save()
        import apply_patch  # noqa: E402
        dst = self.t.root / "build_copy"
        stamp = self.t.root / "build_copy.stamp"
        apply_patch.copy_and_patch(self.t.root / "third_party/lib", dst,
                                   self.t.root / "third_party/patches/lib-zero.patch",
                                   "src/lib.c", stamp)
        self.assertEqual((dst / "src/lib.c").read_bytes(),
                         b"/* Altered by test */\nint lib(void) { return 0; }\n")
        self.assertEqual((self.t.root / "third_party/lib/src/lib.c").read_bytes(),
                         b"int lib(void) { return 1; }\n")
        # Calling again with identical inputs keeps stamp and output intact.
        mtime_before = (dst / "src/lib.c").stat().st_mtime_ns
        apply_patch.copy_and_patch(self.t.root / "third_party/lib", dst,
                                   self.t.root / "third_party/patches/lib-zero.patch",
                                   "src/lib.c", stamp)
        self.assertEqual((dst / "src/lib.c").stat().st_mtime_ns, mtime_before)


@unittest.skipUnless(shutil.which("git"), "git not available")
class ImportTest(unittest.TestCase):
    def git(self, *args, cwd):
        subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "core.autocrlf=false",
                        *args], cwd=cwd, check=True, capture_output=True)

    def test_import_from_tag(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            up = tmp / "upstream"
            up.mkdir()
            (up / "LICENSE").write_bytes(LICENSE)
            (up / "src").mkdir()
            (up / "src" / "lib.c").write_bytes(b"int lib(void) { return 1; }\n")
            (up / "src" / "skip.h").write_bytes(b"/* not declared */\n")
            (up / "README").write_bytes(b"not taken\n")
            self.git("init", "-q", cwd=up)
            self.git("add", "-A", cwd=up)
            self.git("commit", "-q", "-m", "v1", cwd=up)
            self.git("tag", "v1.0", cwd=up)
            # Serve partial clones like GitHub does, so that import takes the filtered path.
            self.git("config", "uploadpack.allowFilter", "true", cwd=up)
            self.git("config", "uploadpack.allowAnySHA1InWant", "true", cwd=up)
            commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=up, capture_output=True, text=True).stdout.strip()

            t = Tree()
            try:
                d = t.manifest["dependencies"][0]
                d.update(upstream="file://" + up.as_posix(), commit=commit, tree_sha256="")
                t.write("third_party/lib/stale.c", b"old\n")      # import replaces the whole directory
                t.save()
                deps.import_dep(t.root, "Lib")
                lib = t.root / "third_party/lib"
                self.assertEqual(deps.tree_files(lib), ["LICENSE", "src/lib.c"])
                self.assertEqual((lib / "LICENSE").read_bytes(), LICENSE)   # raw blob, CRLF untouched
                self.assertEqual(deps.verify(t.root), [])

                # Only the declared files are downloaded: the clone has no blobs, and one fetch
                # brings exactly the missing ones that were asked for.
                fetched = []
                real_git = deps.git
                def spy(args, cwd=None, binary=False, stdin=None):
                    if "fetch" in args:
                        fetched.extend(stdin.decode("ascii").split())
                    return real_git(args, cwd=cwd, binary=binary, stdin=stdin)
                with unittest.mock.patch.object(deps, "git", spy):
                    deps.import_dep(t.root, "Lib")
                blob = lambda p: subprocess.run(["git", "rev-parse", f"HEAD:{p}"], cwd=up, capture_output=True,
                                                text=True).stdout.strip()
                self.assertEqual(sorted(fetched), sorted([blob("LICENSE"), blob("src/lib.c")]))

                d["commit"] = "1" * 40
                t.save()
                with self.assertRaises(deps.DepsError) as cm:
                    deps.import_dep(t.root, "Lib")
                self.assertIn(f"is commit {commit}", str(cm.exception))
            finally:
                t.close()

    def test_import_from_commit(self):
        """When upstream has no tag for the pinned revision (tag == commit), import fetches that commit directly."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            up = tmp / "upstream"
            up.mkdir()
            (up / "LICENSE").write_bytes(LICENSE)
            (up / "src").mkdir()
            (up / "src" / "lib.c").write_bytes(b"int lib(void) { return 1; }\n")
            self.git("init", "-q", cwd=up)
            self.git("add", "-A", cwd=up)
            self.git("commit", "-q", "-m", "v1", cwd=up)
            self.git("config", "uploadpack.allowFilter", "true", cwd=up)
            self.git("config", "uploadpack.allowAnySHA1InWant", "true", cwd=up)
            commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=up, capture_output=True, text=True).stdout.strip()
            # Advance HEAD so the pinned commit is no longer branch tip.
            (up / "src" / "lib.c").write_bytes(b"int lib(void) { return 2; }\n")
            self.git("add", "-A", cwd=up)
            self.git("commit", "-q", "-m", "v2", cwd=up)

            t = Tree()
            try:
                d = t.manifest["dependencies"][0]
                d.update(upstream="file://" + up.as_posix(), tag=commit, commit=commit, tree_sha256="")
                t.save()
                deps.import_dep(t.root, "Lib")
                lib = t.root / "third_party/lib"
                self.assertEqual((lib / "src/lib.c").read_bytes(), b"int lib(void) { return 1; }\n")
                self.assertEqual(deps.verify(t.root), [])
            finally:
                t.close()

    def test_ignored_vendored_file(self):
        """A file a .gitignore hides is on disk (hash matches) but would be left out of the commit."""
        t = Tree()
        try:
            self.git("init", "-q", cwd=t.root)
            self.assertEqual(deps.verify(t.root), [])
            t.write(".gitignore", b"*.c\n")
            errs = deps.verify(t.root)
            self.assertTrue(any("ignored by git" in e and "third_party/lib/src/lib.c" in e for e in errs), errs)
            self.git("add", "-f", "third_party/lib/src/lib.c", cwd=t.root)     # tracked files are not "ignored"
            self.assertEqual(deps.verify(t.root), [])
        finally:
            t.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
