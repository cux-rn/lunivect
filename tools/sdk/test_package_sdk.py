#!/usr/bin/env python3
"""Unit tests for tools/sdk/package_sdk.py (T4S-SDK-01, ADR-0018 §4.2-4.3).

SPDX-License-Identifier: MIT
"""
import json
import os
import pathlib
import posixpath
import re
import stat
import sys
import tarfile
import tempfile
import unittest
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "sdk"))
import package_sdk  # noqa: E402


def make_fake_prefix(base: pathlib.Path, windows: bool = True, with_media: bool = False) -> pathlib.Path:
    prefix = base / "prefix"
    exe = ".exe" if windows else ""
    lib_prefix = "" if windows else "lib"
    lib_ext = ".lib" if windows else ".a"

    files = {
        "include/lunivect.h": b"#pragma once\n#include \"lunivect/core.h\"\n",
        "include/lunivect/core.h": b"/* core */\n",
        f"bin/layoutc{exe}": b"FAKE-LAYOUTC-BINARY",
        f"bin/lnvl-ls{exe}": b"FAKE-LNVL-LS-BINARY",
        f"bin/svgc{exe}": b"FAKE-SVGC-BINARY",
        f"lib/{lib_prefix}lunivect_core{lib_ext}": b"FAKE-CORE-LIB",
        "lib/cmake/Lunivect/LunivectConfig.cmake": b"# config\n",
        "lib/cmake/Lunivect/LunivectConfigVersion.cmake": b"# version\n",
        "lib/cmake/Lunivect/LunivectTargets.cmake": b"# targets\n",
        "lib/cmake/Lunivect/LunivectSvg.cmake": b"# lnv_add_svg\n",
        "share/doc/lunivect/LICENSE": b"MIT License\n",
        "share/doc/lunivect/TRADEMARK.md": b"# Trademark\n",
        "share/doc/lunivect/THIRD_PARTY_NOTICES.txt": b"Third party notices\n",
    }
    if windows:
        files["bin/lunivect.dll"] = b"FAKE-DLL"
    else:
        files["lib/liblunivect.so.0.1.0"] = b"FAKE-SO"
    if with_media:
        files[f"lib/{lib_prefix}lunivect_media{lib_ext}"] = b"FAKE-MEDIA-LIB"

    for rel, content in files.items():
        p = prefix / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(content)
    return prefix


class PackageSdkTests(unittest.TestCase):
    def test_zip_reproducible_and_layout(self):
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            tmp_path = pathlib.Path(tmp)
            prefix = make_fake_prefix(tmp_path, windows=True, with_media=False)
            out_dir = tmp_path / "out"
            arc, digest = package_sdk.check_reproducible(
                prefix, out_dir, ROOT, "1.0.0", "windows-x64", "auto", None, include_docs=True
            )
            self.assertIsNotNone(arc)
            self.assertEqual(arc.name, "lunivect-1.0.0-windows-x64.zip")
            self.assertEqual(len(digest), 64)
            self.assertTrue((out_dir / f"{arc.name}.sha256").is_file())

            with zipfile.ZipFile(arc, "r") as zf:
                names = set(zf.namelist())
                self.assertIn("lunivect-1.0.0-windows-x64/LICENSE", names)
                self.assertIn("lunivect-1.0.0-windows-x64/TRADEMARK.md", names)
                self.assertIn("lunivect-1.0.0-windows-x64/THIRD_PARTY_NOTICES.txt", names)
                self.assertIn("lunivect-1.0.0-windows-x64/SBOM.spdx.json", names)
                self.assertIn("lunivect-1.0.0-windows-x64/SHA256SUMS.txt", names)
                self.assertIn("lunivect-1.0.0-windows-x64/docs/SKILL.md", names)

                # Normalized timestamps and permissions.
                for zi in zf.infolist():
                    self.assertEqual(zi.date_time, (1980, 1, 1, 0, 0, 0))
                    mode = (zi.external_attr >> 16) & 0o777
                    if zi.filename.endswith(("/layoutc.exe", "/lnvl-ls.exe", "/svgc.exe", "/lunivect.dll")):
                        self.assertEqual(mode, 0o755)
                    elif zi.filename.endswith((".h", ".txt", ".md", ".json")):
                        self.assertEqual(mode, 0o644)

                # Core-only prefix SBOM must not include dav1d/media dependencies.
                sbom = json.loads(zf.read("lunivect-1.0.0-windows-x64/SBOM.spdx.json").decode("utf-8"))
                pkg_names = {p["name"] for p in sbom.get("packages", [])}
                self.assertNotIn("dav1d", pkg_names)

    def test_widget_guide_works_without_the_repository(self):
        """Who has only the SDK has to find what the guide on widgets of one's own points to (RFC-0043 §12.4)."""
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            prefix = make_fake_prefix(pathlib.Path(tmp), windows=True)
            entries = package_sdk.collect_entries(prefix, ROOT, "1.0.0", "windows-x64", None, include_docs=True)
            names = {e["rel"] for e in entries}
            guide = "docs/guides/07-custom-widgets.md"
            self.assertIn(guide, names)
            self.assertGreater(self.check_links(entries), 100)
            for name in ("api", "events", "layout", "properties", "widgets"):
                self.assertIn(f"schemas/{name}.schema.json", names)
            for name in ("custom-widget/log_view.c", "custom-widget/view.lnvl", "custom-widget/widgets.json",
                         "widget-test-host/host.c", "widget-test-host/host.h", "hello-ui/main.c",
                         "hello-quad/shaders/generated/quad.h"):
                self.assertIn("examples/" + name, names)
            # The whole project for Gradle, and nothing that a build has left there.
            for name in ("settings.gradle", "gradle/wrapper/gradle-wrapper.properties", "hello/build.gradle", "hello/src/main/AndroidManifest.xml",
                         "hello/src/main/res/values/themes.xml", "permission/src/main/java/org/lunivect/example/permission/MainActivity.java"):
                self.assertIn("examples/android-app/" + name, names)
            self.assertFalse([n for n in names if n.startswith("examples/") and {"build", "libs", ".gradle", ".cxx"} & set(n.split("/"))])
            self.assertNotIn("examples/android-hello/local.properties", names)
            self.assertFalse([n for n in names if n.startswith("examples/") and n.endswith((".png", ".obj", ".o"))])

    def check_links(self, entries) -> int:
        """Every relative link of every document leads to something in the SDK. Returns how many there are."""
        names = {e["rel"] for e in entries}
        count = 0
        for e in entries:
            if not e["rel"].endswith((".md", ".txt")):
                continue
            text = re.sub(r"^\s*```.*?^\s*```", "", e["data"].decode("utf-8"), flags=re.M | re.S)
            for link in re.findall(r"\]\(([^)#:\s]+)(?:#[^)]*)?\)", text):
                target = posixpath.normpath(posixpath.join(posixpath.dirname(e["rel"]), link))
                self.assertTrue(target in names or any(n.startswith(target + "/") for n in names), f"{e['rel']}: {link}")
                count += 1
        return count

    def test_paths_that_the_guides_name_are_there(self):
        """`docs/...` and the like in SKILL.md and the guides are read from the root of the SDK."""
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            prefix = make_fake_prefix(pathlib.Path(tmp), windows=True)
            entries = package_sdk.collect_entries(prefix, ROOT, "1.0.0", "windows-x64", None, include_docs=True)
            names = {e["rel"] for e in entries}
            count = 0
            for e in entries:
                if not re.fullmatch(r"docs/(SKILL|guides/.*|migration/.*)\.md", e["rel"]):
                    continue
                for line in e["data"].decode("utf-8").splitlines():
                    for path in re.findall(r"`((?:docs|schemas|specs|examples|apps)/[^`\s*<]*)", line):
                        path = path.rstrip("/")
                        found = path in names or any(n.startswith(path + "/") for n in names)
                        self.assertTrue(found or "repository" in line, f"{e['rel']}: {path}")
                        count += 1
            self.assertGreater(count, 20)

    def test_cited_example_files_ignores_external_urls(self):
        """External URLs containing /apps/<seg> or /examples/<seg> must not be treated as repo directories."""
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_url_") as tmp:
            repo = pathlib.Path(tmp)
            (repo / "docs" / "guides").mkdir(parents=True)
            (repo / "examples" / "demo").mkdir(parents=True)
            (repo / "examples" / "demo" / "main.c").write_text("int main(void) { return 0; }\n", encoding="utf-8")
            (repo / "docs" / "guides" / "01.md").write_text(
                "See [MS](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies) "
                "and `examples/demo/main.c`.\n",
                encoding="utf-8",
            )
            cited = [rel for rel, _ in package_sdk.cited_example_files(repo)]
            self.assertEqual(cited, ["examples/demo/main.c"])

    def test_links_are_made_for_the_sdk(self):
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            repo = pathlib.Path(tmp)
            (repo / "docs" / "rfc").mkdir(parents=True)
            (repo / "docs" / "rfc" / "0001.md").write_text("x\n", encoding="utf-8")
            (repo / "LATER.md").write_text("x\n", encoding="utf-8")

            def link(text, rel="docs/guides/01.md", source="docs/guides/01.md"):
                entries = {rel: {"data": text.encode("utf-8")}, "docs/SKILL.md": {"data": b""}, "examples/one/main.c": {"data": b""}}
                package_sdk.link_docs(entries, {rel: source, "docs/SKILL.md": "SKILL.md"}, repo)
                return entries[rel]["data"].decode("utf-8")

            self.assertEqual(link("[a](../../SKILL.md) [b](../../SKILL.md#x)"), "[a](../SKILL.md) [b](../SKILL.md#x)")
            self.assertEqual(link("[a](../../examples/one/) [b](#here) [c](https://example.org/x)"),
                             "[a](../../examples/one/) [b](#here) [c](https://example.org/x)")
            self.assertEqual(link("[a](../rfc/0001.md#2)"), f"[a]({package_sdk.REPOSITORY_URL}/blob/main/docs/rfc/0001.md#2)")
            self.assertEqual(link("[a](../rfc/)"), f"[a]({package_sdk.REPOSITORY_URL}/tree/main/docs/rfc)")
            self.assertEqual(link("[a](SKILL.md) [b](examples/one/main.c)", "docs/llms.txt", "llms.txt"),
                             "[a](SKILL.md) [b](../examples/one/main.c)")
            self.assertEqual(link("```\nm[a](b)\n```\n"), "```\nm[a](b)\n```\n")
            for lost in ("../rfc/0002.md", "../../LATER.md", "../../examples/two/", "02.md"):
                with self.assertRaisesRegex(package_sdk.SdkPackageError, re.escape(lost)):
                    link(f"[a]({lost})")

    def test_cited_example_has_to_exist(self):
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            repo = pathlib.Path(tmp) / "repo"
            (repo / "docs" / "guides").mkdir(parents=True)
            (repo / "examples" / "one").mkdir(parents=True)
            (repo / "examples" / "one" / "main.c").write_text("int x;\n", encoding="utf-8")
            (repo / "examples" / "one" / "picture.png").write_bytes(b"left over from a run")
            guide = repo / "docs" / "guides" / "01.md"
            guide.write_text("see [one](../../examples/one/) and `examples/one/main.c`\n", encoding="utf-8")
            self.assertEqual([rel for rel, _ in package_sdk.cited_example_files(repo)], ["examples/one/main.c"])
            guide.write_text("see [two](../../examples/two/)\n", encoding="utf-8")
            with self.assertRaisesRegex(package_sdk.SdkPackageError, "examples/two"):
                package_sdk.cited_example_files(repo)

    def test_targz_reproducible_and_zero_metadata(self):
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            tmp_path = pathlib.Path(tmp)
            prefix = make_fake_prefix(tmp_path, windows=False, with_media=True)
            out_dir = tmp_path / "out"
            arc, _ = package_sdk.check_reproducible(
                prefix, out_dir, ROOT, "1.0.0", "linux-x64", "auto", None, include_docs=False
            )
            self.assertEqual(arc.name, "lunivect-1.0.0-linux-x64.tar.gz")

            # Check raw gzip header mtime bytes [4:8] are zero.
            raw = arc.read_bytes()
            self.assertEqual(raw[0:2], b"\x1f\x8b")
            self.assertEqual(raw[4:8], b"\x00\x00\x00\x00")

            with tarfile.open(arc, "r:gz") as tf:
                members = tf.getmembers()
                self.assertGreater(len(members), 10)
                for ti in members:
                    self.assertEqual(ti.mtime, 0)
                    self.assertEqual(ti.uid, 0)
                    self.assertEqual(ti.gid, 0)
                    self.assertEqual(ti.uname, "")
                    self.assertEqual(ti.gname, "")
                    if ti.name.endswith(("/layoutc", "/lnvl-ls", "/svgc", "/liblunivect.so.0.1.0")):
                        self.assertEqual(ti.mode, 0o755)

                sbom_member = tf.extractfile("lunivect-1.0.0-linux-x64/SBOM.spdx.json")
                sbom = json.loads(sbom_member.read().decode("utf-8"))
                pkg_names = {p["name"] for p in sbom.get("packages", [])}
                self.assertIn("dav1d", pkg_names)

    def test_missing_required_file_rejected(self):
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            tmp_path = pathlib.Path(tmp)
            prefix = make_fake_prefix(tmp_path, windows=True)
            (prefix / "share" / "doc" / "lunivect" / "TRADEMARK.md").unlink()
            with self.assertRaises(package_sdk.SdkPackageError) as ctx:
                package_sdk.package_sdk(prefix, tmp_path / "out", ROOT, "1.0.0", "windows-x64", "zip")
            self.assertIn("TRADEMARK.md", str(ctx.exception))

    def test_tampered_archive_rejected(self):
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            tmp_path = pathlib.Path(tmp)
            prefix = make_fake_prefix(tmp_path, windows=True)
            out_dir = tmp_path / "out"
            arc, sidecar, _ = package_sdk.package_sdk(
                prefix, out_dir, ROOT, "1.0.0", "windows-x64", "zip", include_docs=False
            )
            # Rewrite zip with one modified file while keeping old SHA256SUMS.txt.
            tampered = out_dir / "tampered.zip"
            with zipfile.ZipFile(arc, "r") as src, zipfile.ZipFile(tampered, "w") as dst:
                for zi in src.infolist():
                    data = src.read(zi)
                    if zi.filename.endswith("/include/lunivect.h"):
                        data += b"/* tampered */\n"
                    dst.writestr(zi, data)
            with self.assertRaises(package_sdk.SdkPackageError) as ctx:
                package_sdk.verify_archive(tampered)
            self.assertIn("SHA-256 mismatch", str(ctx.exception))
            self.assertTrue(sidecar.is_file())

    def test_symlinks_preserved_and_escape_rejected(self):
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_test_") as tmp:
            tmp_path = pathlib.Path(tmp)
            prefix = make_fake_prefix(tmp_path, windows=False)
            link_ok = prefix / "lib" / "liblunivect.so"
            try:
                os.symlink("liblunivect.so.0.1.0", link_ok)
            except (OSError, NotImplementedError):
                self.skipTest("host environment does not permit creating symlinks")

            arc, _, _ = package_sdk.package_sdk(
                prefix, tmp_path / "out", ROOT, "1.0.0", "macos-arm64", "tar.gz", include_docs=False
            )
            n_files, n_links = package_sdk.verify_archive(arc)
            self.assertGreater(n_files, 5)
            self.assertEqual(n_links, 1)

            # Escaping symlink must be rejected.
            outside = tmp_path / "outside.txt"
            outside.write_bytes(b"secret")
            os.symlink("../../outside.txt", prefix / "lib" / "escape.so")
            with self.assertRaises(package_sdk.SdkPackageError) as ctx:
                package_sdk.package_sdk(
                    prefix, tmp_path / "out2", ROOT, "1.0.0", "macos-arm64", "tar.gz", include_docs=False
                )
            self.assertIn("escapes SDK prefix", str(ctx.exception))

    def test_verify_archive_rejects_traversal_duplicates_and_windows_symlinks(self):
        # 15-tools.md #1: path traversal, duplicate entries, case collision, drive/backslash symlinks.
        import zipfile
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_sec_") as tmp:
            tmp_path = pathlib.Path(tmp)
            prefix = make_fake_prefix(tmp_path, windows=True)
            arc, _, _ = package_sdk.package_sdk(
                prefix, tmp_path / "out", ROOT, "1.0.0", "windows-x64", "zip", include_docs=False
            )

            # 1a. Traversal member in zip.
            bad_trav = tmp_path / "trav.zip"
            with zipfile.ZipFile(arc, "r") as zin, zipfile.ZipFile(bad_trav, "w") as zout:
                for item in zin.infolist():
                    zout.writestr(item, zin.read(item.filename))
                zout.writestr("lunivect-1.0.0-windows-x64/../../evil.txt", b"pwn")
            with self.assertRaises(package_sdk.SdkPackageError):
                package_sdk.verify_archive(bad_trav)

            # 1b. Duplicate member shadowing in zip.
            bad_dup = tmp_path / "dup.zip"
            with zipfile.ZipFile(arc, "r") as zin, zipfile.ZipFile(bad_dup, "w") as zout:
                for item in zin.infolist():
                    zout.writestr(item, zin.read(item.filename))
                zout.writestr("lunivect-1.0.0-windows-x64/include/lunivect.h", b"shadow")
            with self.assertRaises(package_sdk.SdkPackageError):
                package_sdk.verify_archive(bad_dup)

            # 1c. Backslash escaping symlink & drive-letter symlink.
            with self.assertRaises(package_sdk.SdkPackageError):
                package_sdk._validate_symlink_target_posix("lib/a", "..\\..\\evil")
            with self.assertRaises(package_sdk.SdkPackageError):
                package_sdk._validate_symlink_target_posix("lib/a", "C:/Windows/System32/cmd.exe")

    def test_shared_only_prefix_infers_from_cmake_or_raises_and_version_strict(self):
        # 15-tools.md #6 & #16: no silent fallback to ["core"] or "0.0.0".
        with tempfile.TemporaryDirectory(prefix="lnv_sdk_mod_") as tmp:
            tmp_path = pathlib.Path(tmp)
            # Shared-only prefix with no static libs and no CMake target list -> must raise.
            shared_only = tmp_path / "shared_only"
            (shared_only / "lib").mkdir(parents=True)
            (shared_only / "lib" / "liblunivect.so").write_bytes(b"ELF")
            with self.assertRaises(package_sdk.SdkPackageError):
                package_sdk.infer_installed_modules(shared_only)

            # Shared-only prefix with LunivectTargets.cmake -> infers declared components.
            cfg = shared_only / "lib" / "cmake" / "Lunivect" / "LunivectTargets.cmake"
            cfg.parent.mkdir(parents=True)
            cfg.write_text("add_library(Lunivect::Core SHARED)\nadd_library(Lunivect::UI SHARED)\n", encoding="utf-8")
            self.assertEqual(package_sdk.infer_installed_modules(shared_only), ["core", "ui"])

            # Bad CMakeLists.txt version -> must raise instead of returning "0.0.0".
            bad_repo = tmp_path / "bad_repo"
            bad_repo.mkdir()
            (bad_repo / "CMakeLists.txt").write_text("cmake_minimum_required(VERSION 3.25)\n", encoding="utf-8")
            with self.assertRaises(package_sdk.SdkPackageError):
                package_sdk.read_project_version(bad_repo)
            # Spaced `project (` must parse cleanly.
            (bad_repo / "CMakeLists.txt").write_text("project (Lunivect VERSION 1.2.3 LANGUAGES C)\n", encoding="utf-8")
            self.assertEqual(package_sdk.read_project_version(bad_repo), "1.2.3")


if __name__ == "__main__":
    unittest.main(verbosity=2)
