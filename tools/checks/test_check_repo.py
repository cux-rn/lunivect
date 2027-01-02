#!/usr/bin/env python3
"""Self-test for check_repo.py: each check must flag a deliberately violating file.

Run: python tools/checks/test_check_repo.py      (CI runs it in the "Repository checks" job)
SPDX-License-Identifier: MIT
"""
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_repo  # noqa: E402

SPDX = "/* SPDX-License-Identifier: MIT */\n"

MODULES = {
    "modules": {
        "core": {"target": "Lunivect::Core", "deps": []},
        "gpu": {"target": "Lunivect::GPU", "deps": ["core"]},
        "platform": {"target": "Lunivect::Platform", "deps": ["core"]},
        "render2d": {"target": "Lunivect::Render2D", "deps": ["gpu"]},
        "layout": {"target": "Lunivect::Layout", "deps": ["render2d"], "subdirs": {"syntax": ["core"]}},
    }
}


class Tree:
    """A minimal, clean repository in a temporary directory."""

    def __init__(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self._tmp.name)
        self.write("tools/checks/modules.json", json.dumps(MODULES))
        self.write("include/lunivect/core/base.h", SPDX + "#include <stdint.h>\n")
        self.write("include/lunivect/gpu.h", SPDX + '#include "lunivect/core/base.h"\n')
        self.write("src/core/base.c", SPDX + '#include "lunivect/core/base.h"\n#include "os.h"\n')
        self.write("src/core/os.h", SPDX)
        self.write("src/gpu/device.c", SPDX + '#include "lunivect/gpu.h"\n#include <lunivect/core/base.h>\n')
        self.write("src/gpu/CMakeLists.txt", "target_link_libraries(lunivect_gpu PUBLIC Lunivect::Core)\n")
        self.write("src/render2d/draw.c", SPDX + '#include "lunivect/gpu.h"\n#include "lunivect/core/base.h"\n')
        self.write("src/layout/syntax/lexer.c", SPDX + '#include "lunivect/core/base.h"\n')
        self.write("src/layout/runtime/build.c", SPDX + '#include "lunivect/gpu.h"\n')
        self.write("tools/run.bat", "@echo off\r\necho hi\r\n")
        self.write("docs/rules.md", "TODO entries need a task id.\n")

    def write(self, rel, text, raw=None):
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(raw if raw is not None else text.encode("utf-8"))
        return p

    def errors(self, allow_missing_configs=True):
        return check_repo.run_checks(self.root, allow_missing_configs=allow_missing_configs)

    def close(self):
        self._tmp.cleanup()


class CheckRepoTest(unittest.TestCase):
    def setUp(self):
        self.t = Tree()

    def tearDown(self):
        self.t.close()

    def assertFlags(self, fragment):
        errs = self.t.errors()
        self.assertTrue(any(fragment in e for e in errs), f"expected '{fragment}' in {errs}")

    def test_clean_tree_passes(self):
        self.assertEqual(self.t.errors(), [])

    # 1
    def test_bom(self):
        self.t.write("docs/bom.md", "", raw=b"\xef\xbb\xbfhello\n")
        self.assertFlags("docs/bom.md: UTF-8 BOM")

    def test_crlf(self):
        self.t.write("docs/crlf.md", "", raw=b"a\r\nb\r\n")
        self.assertFlags("docs/crlf.md: CRLF line endings")

    def test_batch_needs_crlf(self):
        self.t.write("tools/lf.bat", "@echo off\necho hi\n")
        self.assertFlags("tools/lf.bat: batch file must use CRLF")

    def test_not_utf8(self):
        self.t.write("docs/latin1.md", "", raw=b"caf\xe9\n")
        self.assertFlags("docs/latin1.md: not UTF-8")

    def test_vendored_code_skipped_own_third_party_files_checked(self):
        self.t.write("third_party/lib/lib.c", "", raw=b"int x;\r\n")      # upstream bytes: deps.py's job
        self.assertEqual(self.t.errors(), [])
        self.t.write("third_party/CMakeLists.txt", "", raw=b"add_library(x)\r\n")
        self.assertFlags("third_party/CMakeLists.txt: CRLF line endings")

    # 10
    def test_conflict_marker(self):
        lt, gt = "<" * 7, ">" * 7
        self.t.write("docs/merged.md", f"a\n{lt} HEAD\nb\n=======\nc\n{gt} origin/main\n")
        self.assertFlags("docs/merged.md:2: unresolved merge conflict marker")
        self.assertFlags("docs/merged.md:6: unresolved merge conflict marker")

    def test_markdown_heading_underline_passes(self):
        self.t.write("docs/heading.md", "Title\n=======\n\ntext\n")
        self.assertEqual(self.t.errors(), [])

    # 2
    def test_cross_module_internal_include(self):
        self.t.write("src/gpu/bad.c", SPDX + '#include "../core/os.h"\n')
        self.assertFlags("src/gpu/bad.c:2: src/gpu includes internal header of src/core")

    def test_cross_module_internal_include_allowlist_is_narrow(self):
        mods = json.loads(json.dumps(MODULES))
        mods["modules"]["ui"] = {"target": "Lunivect::UI", "deps": ["render2d"]}
        self.t.write("tools/checks/modules.json", json.dumps(mods))
        self.t.write("src/core/win32_overlay_bridge.h", SPDX)
        self.t.write("src/gpu/dxgi.c", SPDX + '#include "../core/win32_overlay_bridge.h"\n')
        self.assertEqual(self.t.errors(), [])
        self.t.write("src/ui/widgets/bad.c", SPDX + '#include "../../core/os.h"\n')
        self.assertFlags("src/ui/widgets/bad.c:2: src/ui includes internal header of src/core")
        self.t.write("src/ui/bad_bridge.c", SPDX + '#include "../core/win32_overlay_bridge.h"\n')
        self.assertFlags("src/ui/bad_bridge.c:2: src/ui includes internal header of src/core")

    # 3
    def test_poc_include(self):
        self.t.write("poc/exp/hack.h", SPDX)
        self.t.write("src/core/uses_poc.c", SPDX + '#include "../../poc/exp/hack.h"\n')
        self.assertFlags("src/core/uses_poc.c:2: includes experimental code from poc/")

    # 4
    def test_os_header_in_public_header(self):
        self.t.write("include/lunivect/core/bad.h", SPDX + "#include <windows.h>\n")
        self.assertFlags("include/lunivect/core/bad.h:2: public header includes an OS header")

    # 5
    def test_todo_without_task(self):
        self.t.write("src/core/todo.c", SPDX + "/* TODO: later */\n")
        self.assertFlags("src/core/todo.c:2: TODO/FIXME without task id")

    def test_todo_with_task_passes(self):
        self.t.write("src/core/todo.c", SPDX + "/* TODO(T1-CORE-06): work stealing */\n")
        self.assertEqual(self.t.errors(), [])

    # 6
    def test_missing_spdx(self):
        self.t.write("src/core/nolicense.c", "int x;\n")
        self.assertFlags("src/core/nolicense.c: missing SPDX-License-Identifier")

    # 7
    def test_module_cycle(self):
        mods = json.loads(json.dumps(MODULES))
        mods["modules"]["core"]["deps"] = ["render2d"]
        self.t.write("tools/checks/modules.json", json.dumps(mods))
        self.assertFlags("dependency cycle")

    def test_unknown_dependency_in_graph(self):
        mods = json.loads(json.dumps(MODULES))
        mods["modules"]["gpu"]["deps"] = ["core", "physics"]
        self.t.write("tools/checks/modules.json", json.dumps(mods))
        self.assertFlags("gpu depends on unknown module physics")

    def test_undeclared_module_directory(self):
        self.t.write("src/physics/world.c", SPDX)
        self.assertFlags("src/physics: not a module declared")

    def test_forbidden_header_dependency(self):
        # GPU must not depend on Platform (04-modules.md: embedding requirement).
        self.t.write("src/gpu/swapchain.c", SPDX + '#include "lunivect/platform/window.h"\n')
        self.assertFlags("src/gpu/swapchain.c:2: module gpu must not use platform")

    def test_forbidden_dependency_in_public_header(self):
        self.t.write("include/lunivect/gpu_d3d11.h", SPDX + "#include <lunivect/render2d.h>\n")
        self.assertFlags("include/lunivect/gpu_d3d11.h:2: module gpu must not use render2d")

    def test_transitive_dependency_allowed(self):
        self.t.write("src/render2d/uses_core.c", SPDX + '#include "lunivect/core/base.h"\n')
        self.assertEqual(self.t.errors(), [])

    def test_subdir_restriction(self):
        self.t.write("src/layout/syntax/parser.c", SPDX + '#include "lunivect/gpu.h"\n')
        self.assertFlags("src/layout/syntax/parser.c:2: module layout/syntax must not use gpu")

    def test_unknown_module_header(self):
        self.t.write("src/gpu/x.c", SPDX + '#include "lunivect/physics/world.h"\n')
        self.assertFlags("src/gpu/x.c:2: includes header of unknown module physics")

    def test_forbidden_cmake_link(self):
        self.t.write("src/gpu/CMakeLists.txt", "target_link_libraries(lunivect_gpu PRIVATE Lunivect::Platform)\n")
        self.assertFlags("src/gpu/CMakeLists.txt:1: module gpu must not link Lunivect::Platform")

    # 8
    def _generator(self, produced):
        self.t.write("tools/gen/make.py",
                     "import pathlib, sys\n"
                     "out = pathlib.Path(sys.argv[1]) / 'gen'\n"
                     "out.mkdir(parents=True, exist_ok=True)\n"
                     f"(out / 'table.h').write_text({produced!r}, newline='\\n')\n")
        self.t.write("tools/checks/generated.json", json.dumps({
            "generators": [{"name": "table", "command": ["python", "tools/gen/make.py", "{out}"],
                            "outputs": ["gen/table.h"]}]}))

    def test_generated_up_to_date_passes(self):
        self._generator("v2\n")
        self.t.write("gen/table.h", "v2\n")
        self.assertEqual(self.t.errors(), [])

    def test_generated_stale(self):
        self._generator("v2\n")
        self.t.write("gen/table.h", "v1\n")
        self.assertFlags("gen/table.h: out of date, re-run generator table")

    def test_generated_missing(self):
        self._generator("v2\n")
        self.assertFlags("gen/table.h: generated file is not committed")

    def test_generated_other_platform_skipped(self):
        self._generator("v2\n")
        gen = json.loads((self.t.root / "tools/checks/generated.json").read_text())
        gen["generators"][0]["platforms"] = ["no-such-platform"]
        self.t.write("tools/checks/generated.json", json.dumps(gen))
        self.assertEqual(self.t.errors(), [])   # stale output, but not checked on this platform

    def test_generated_this_platform_checked(self):
        self._generator("v2\n")
        gen = json.loads((self.t.root / "tools/checks/generated.json").read_text())
        gen["generators"][0]["platforms"] = [sys.platform]
        self.t.write("tools/checks/generated.json", json.dumps(gen))
        self.t.write("gen/table.h", "v1\n")
        self.assertFlags("gen/table.h: out of date")

    # ---- check 9: LNV_ERR_NOT_IMPLEMENTED registry ---------------------------------------------

    _UNFINISHED = (SPDX + "LnvResult lnv_gpu_shiny(int x)\n{\n"
                   "    if (x == 1) return LNV_ERR_NOT_IMPLEMENTED;   /* a site */\n"
                   "    return LNV_OK;\n}\n\n"
                   "static int lnv_gpu_check_(LnvResult r)\n{\n"
                   "    /* LNV_ERR_NOT_IMPLEMENTED in a comment, and a comparison: not sites */\n"
                   "    return r == LNV_ERR_NOT_IMPLEMENTED;\n}\n")

    def _registry(self, *names):
        rows = "".join(f"| `{n}` | why | 2 |\n" for n in names)
        self.t.write("docs/status/feature-matrix.md",
                     "# matrix\n\n## 未实现登记（x）\n\n| 函数 | 何时 | 计划 |\n|---|---|---|\n" + rows + "\n## next\n")

    def test_unregistered_not_implemented(self):
        self.t.write("src/gpu/shiny.c", self._UNFINISHED)
        self.assertFlags("no '## 未实现登记' table, but 1 function(s) return LNV_ERR_NOT_IMPLEMENTED")
        self._registry("lnv_gpu_other")
        self.assertFlags("src/gpu/shiny.c:4: lnv_gpu_shiny returns LNV_ERR_NOT_IMPLEMENTED but is not registered")

    def test_registered_not_implemented_passes(self):
        self.t.write("src/gpu/shiny.c", self._UNFINISHED)
        self._registry("lnv_gpu_shiny")
        self.assertEqual(self.t.errors(), [])   # the comparison in lnv_gpu_check_ is not a site

    def test_stale_registry_row(self):
        self._registry("lnv_gpu_done_now")
        self.assertFlags("lnv_gpu_done_now is registered as returning LNV_ERR_NOT_IMPLEMENTED, but no longer does")

    def test_bridge_header_rules(self):
        mods = json.loads((self.t.root / "tools/checks/modules.json").read_text())
        mods["modules"]["media"] = {"target": "Lunivect::Media", "deps": ["gpu"]}
        mods["modules"]["ui"] = {"target": "Lunivect::UI", "deps": ["render2d"]}
        self.t.write("tools/checks/modules.json", json.dumps(mods))
        self.t.write("include/lunivect/media.h", SPDX + '#include "lunivect/gpu.h"\n')
        self.t.write("include/lunivect/ui.h", SPDX + '#include "lunivect/render2d.h"\n')
        self.t.write("include/lunivect/media_ui.h", SPDX + '#include "lunivect/media.h"\n#include "lunivect/ui.h"\n')
        self.assertEqual(self.t.errors(), [])
        # Single-module source must not include the two-module bridge header.
        self.t.write("src/media/bad.c", SPDX + '#include "lunivect/media_ui.h"\n')
        self.assertFlags("src/media/bad.c:2: module media must not use bridge media_ui (requires ui)")
        # Bridge header itself must not include undeclared third modules (e.g. platform).
        (self.t.root / "src/media/bad.c").unlink()
        self.t.write("include/lunivect/media_ui.h",
                     SPDX + '#include "lunivect/media.h"\n#include "lunivect/platform.h"\n')
        self.assertFlags("include/lunivect/media_ui.h:3: module media_ui must not use platform")

    # ---- check 10: every tests/fuzz/fuzz_*.c is listed in ci.yml with a corpus -----------------

    def test_fuzz_ci_completeness(self):
        self.t.write("tests/fuzz/fuzz_alpha.c", SPDX + "int f(void) { return 0; }\n")
        self.t.write("tests/fuzz/fuzz_beta.c", SPDX + "int g(void) { return 0; }\n")
        self.t.write("tests/fuzz/corpus/alpha/seed.bin", "a")
        self.t.write("tests/fuzz/corpus/beta/seed.bin", "b")
        # Missing beta from ci.yml -> flagged
        self.t.write(".github/workflows/ci.yml",
                     "jobs:\n  fuzz:\n    steps:\n      - run: |\n          for t in alpha; do\n            echo $t\n          done\n")
        self.assertFlags("tests/fuzz/fuzz_beta.c: fuzz target 'beta' is missing from .github/workflows/ci.yml fuzz list")
        # Stale target gamma in ci.yml -> flagged
        self.t.write(".github/workflows/ci.yml",
                     "jobs:\n  fuzz:\n    steps:\n      - run: |\n          for t in alpha beta gamma; do\n            echo $t\n          done\n")
        self.assertFlags(".github/workflows/ci.yml: fuzz target 'gamma' has no matching tests/fuzz/fuzz_gamma.c")
        # Exact match with corpus -> passes
        self.t.write(".github/workflows/ci.yml",
                     "jobs:\n  fuzz:\n    steps:\n      - run: |\n          for t in alpha beta; do\n            echo $t\n          done\n")
        self.assertEqual(self.t.errors(), [])
        # Missing corpus -> flagged
        (self.t.root / "tests/fuzz/corpus/beta/seed.bin").unlink()
        self.assertFlags("tests/fuzz/fuzz_beta.c: missing non-empty corpus directory tests/fuzz/corpus/beta/")

    # ---- check 11: RFC-0021 versioned struct size must not compare against sizeof(T) ----------

    def test_rfc0021_no_sizeof_size_compare(self):
        # Allowed: initialization, static_assert against frozen constant, comments, and constant checks.
        self.t.write(
            "include/lunivect/core/alloc.h",
            SPDX
            + "/* a->size < sizeof(LnvAllocator) in a comment is fine */\n"
            + "static inline void ok_init(LnvAllocator *a) {\n"
            + "    a->size = (uint32_t)sizeof(LnvAllocator);\n"
            + "    if (a->size < LNV_ALLOCATOR_SIZE_1_0) return;\n"
            + "}\n",
        )
        self.t.write(
            "src/core/alloc.c",
            SPDX
            + "_Static_assert(LNV_ALLOCATOR_SIZE_1_0 <= sizeof(LnvAllocator), \"ok\");\n"
            + "int ok_fn(const LnvFileSystem *fs) { return fs->size >= LNV_FILE_SYSTEM_SIZE_1_0; }\n",
        )
        self.assertEqual(self.t.errors(), [])

        # Violation in include/ (LHS ->size < sizeof(LnvAllocator))
        self.t.write(
            "include/lunivect/core/alloc.h",
            SPDX + "static inline int bad(const LnvAllocator *a) { return a->size < sizeof(LnvAllocator); }\n",
        )
        self.assertFlags("include/lunivect/core/alloc.h:2: compares .size/->size against sizeof(LnvAllocator)")

        # Violation in src/ with cast and dot access (.size >= (uint32_t)sizeof(LnvGlyphRasterDesc))
        (self.t.root / "include/lunivect/core/alloc.h").unlink()
        self.t.write(
            "src/core/alloc.c",
            SPDX + "int bad2(LnvGlyphRasterDesc d) { return d.size >= (uint32_t)sizeof(LnvGlyphRasterDesc); }\n",
        )
        self.assertFlags("src/core/alloc.c:2: compares .size/->size against sizeof(LnvGlyphRasterDesc)")

        # Violation in reversed operand order (sizeof(LnvFileSystem) > fs->size)
        self.t.write(
            "src/core/alloc.c",
            SPDX + "int bad3(const LnvFileSystem *fs) { return sizeof(LnvFileSystem) > fs->size; }\n",
        )
        self.assertFlags("src/core/alloc.c:2: compares .size/->size against sizeof(LnvFileSystem)")

    # ---- check 12: 1.0 C ABI gate (tools/checks/check_abi.py) ----------------------------------

    def test_abi_gate_self_tests(self):
        import test_check_abi
        suite = unittest.defaultTestLoader.loadTestsFromModule(test_check_abi)
        res = unittest.TestResult()
        suite.run(res)
        self.assertEqual(res.failures, [], res.failures)
        self.assertEqual(res.errors, [], res.errors)
        self.assertGreaterEqual(res.testsRun, 6)

    # ---- check 13: Markdown relative link existence (T4S-DOC-01) -------------------------------

    def test_markdown_relative_links(self):
        self.t.write("docs/target.md", "# Target\n")
        self.t.write(
            "docs/index.md",
            "See [target](target.md), [sec](target.md#s1), [ext](https://example.com/nope), "
            "[anchor](#local), and `[inline](missing_inline.md)`.\n"
            "```md\n[fenced](missing_fenced.md)\n```\n",
        )
        self.assertEqual(self.t.errors(), [])

        self.t.write("docs/broken.md", "Broken [link](does_not_exist.md#top).\n")
        self.assertFlags("docs/broken.md:1: broken relative link (does_not_exist.md#top)")
        (self.t.root / "docs/broken.md").unlink()

        self.t.write("docs/escape.md", "Escape [out](../../../../etc/passwd).\n")
        self.assertFlags("docs/escape.md:1: relative link escapes repository")

    # ---- check 14: user docs API identifier existence (T4S-DOC-01) -----------------------------

    def test_doc_api_identifiers(self):
        self.t.write(
            "include/lunivect/core/base.h",
            SPDX
            + "#define LNV_OK 0\n"
            + "typedef struct LnvContext LnvContext;\n"
            + "int lnv_context_create(void);\n"
            + "int lnv_gpu_import_d3d11(void);\n"
            + "int lnv_gpu_import_vulkan(void);\n",
        )
        # Valid docs: real identifiers, brace shorthand, glob wildcard, and migration old-name column.
        self.t.write(
            "docs/guides/ok.md",
            "Use `LnvContext`, `lnv_context_create`, `LNV_OK`, `lnv_gpu_import_{d3d11,vulkan}`, "
            "and `lnv_*` / `LNV_*_SIZE_1_0`.\n",
        )
        self.t.write(
            "docs/migration/ok.md",
            "| Item | 0.x 写法 | 1.0 写法 |\n"
            "|---|---|---|\n"
            "| Renamed | `LnvOldName` | `LnvContext` |\n",
        )
        self.assertEqual(self.t.errors(), [])

        # Unknown identifier in guide is caught.
        self.t.write("docs/guides/bad.md", "Call `lnv_canvas_fill_circle` or `LnvBrush`.\n")
        self.assertFlags("docs/guides/bad.md:1: unknown API identifier 'lnv_canvas_fill_circle'")
        self.assertFlags("docs/guides/bad.md:1: unknown API identifier 'LnvBrush'")
        (self.t.root / "docs/guides/bad.md").unlink()

        # Unknown expansion inside brace shorthand is caught.
        self.t.write("docs/guides/bad_brace.md", "Use `lnv_gpu_import_{d3d11,bogus}`.\n")
        self.assertFlags("docs/guides/bad_brace.md:1: unknown API identifier 'lnv_gpu_import_bogus'")
        (self.t.root / "docs/guides/bad_brace.md").unlink()

        # What shaders of the application can use is known, and what tools/shaderc makes of them.
        self.t.write("include/lunivect/shaders/x.hlsli", "// lnv_not_there\nfloat4 lnv_source(float2 p);\n")
        self.t.write("docs/guides/own_filter.md", "`lnv_source`, `lnv_filter_effect_haze()`\n")
        self.assertEqual(self.t.errors(), [])
        self.t.write("docs/guides/own_filter.md", "`lnv_not_there`\n")
        self.assertFlags("docs/guides/own_filter.md:1: unknown API identifier 'lnv_not_there'")
        (self.t.root / "docs/guides/own_filter.md").unlink()

        # So are the Java classes that a manifest names, and the library of GameActivity.
        self.t.write("docs/guides/android.md", "`org.lunivect.platform.LnvThing`, `lnv_agdk`\n")
        self.assertFlags("docs/guides/android.md:1: unknown API identifier 'LnvThing'")
        self.t.write("src/platform/android/java/org/lunivect/platform/LnvThing.java", "/* LnvOther */\npublic final class LnvThing {}\n")
        self.t.write("third_party/CMakeLists.txt", "add_library(lnv_agdk STATIC a.c)\n")
        self.assertEqual(self.t.errors(), [])
        self.t.write("docs/guides/android.md", "`LnvOther`\n")
        self.assertFlags("docs/guides/android.md:1: unknown API identifier 'LnvOther'")
        (self.t.root / "docs/guides/android.md").unlink()

        # So is the function that compiles .svg files, but not what its file only talks about.
        self.t.write("docs/guides/icons.md", "`lnv_add_svg(my-app)`\n")
        self.assertFlags("docs/guides/icons.md:1: unknown API identifier 'lnv_add_svg'")
        self.t.write("cmake/LunivectSvg.cmake", "# lnv_not_there\nfunction(lnv_add_svg target)\nendfunction()\n")
        self.assertEqual(self.t.errors(), [])
        self.t.write("docs/guides/icons.md", "`lnv_not_there`\n")
        self.assertFlags("docs/guides/icons.md:1: unknown API identifier 'lnv_not_there'")
        (self.t.root / "docs/guides/icons.md").unlink()

        # And the one that makes a program, with the header that it writes.
        self.t.write("docs/guides/app.md", "`lnv_add_app(my-app)` `LNV_APP_INFO_NAME`\n")
        self.assertFlags("docs/guides/app.md:1: unknown API identifier 'lnv_add_app'")
        self.t.write("cmake/LunivectApp.cmake", "function(lnv_add_app target)\nendfunction()\n")
        self.assertFlags("docs/guides/app.md:1: unknown API identifier 'LNV_APP_INFO_NAME'")
        self.t.write("cmake/app/lnv_app_info.h.in", "#define LNV_APP_INFO_NAME \"@c_NAME@\"\n")
        self.assertEqual(self.t.errors(), [])
        (self.t.root / "docs/guides/app.md").unlink()

        # Unknown identifier in 1.0 column of migration table is caught (only 0.x column is exempt).
        self.t.write(
            "docs/migration/bad.md",
            "| Item | 0.x 写法 | 1.0 写法 |\n"
            "|---|---|---|\n"
            "| Bad | `LnvOldName` | `LnvDoesNotExist` |\n",
        )
        self.assertFlags("docs/migration/bad.md:3: unknown API identifier 'LnvDoesNotExist'")

    # ---- 15-tools.md #5, #7, #11, #15, #18 regressions ---------------------------------------

    def test_missing_configs_and_abi_baseline_fail_closed_by_default(self):
        # 15-tools.md #7: default run_checks() fails when specs/abi-1.0.json, modules.json, etc. are missing.
        strict_errs = self.t.errors(allow_missing_configs=False)
        self.assertTrue(any("specs/abi-1.0.json is missing" in e for e in strict_errs), strict_errs)
        self.assertTrue(any("tools/checks/generated.json" in e for e in strict_errs), strict_errs)
        self.assertTrue(any("tests/fuzz" in e for e in strict_errs), strict_errs)
        (self.t.root / "tools/checks/modules.json").unlink()
        strict_errs2 = self.t.errors(allow_missing_configs=False)
        self.assertTrue(any("tools/checks/modules.json" in e for e in strict_errs2), strict_errs2)

    def test_nul_byte_mixed_todo_struct_sizeof_and_not_implemented_obj_c(self):
        # 15-tools.md #15:
        # 1) NUL byte in .c file must fail instead of silently skipping.
        self.t.write("src/core/nul.c", "", raw=b"/* SPDX-License-Identifier: MIT */\nint x;\x00\n")
        self.assertFlags("src/core/nul.c: unexpected NUL byte")
        (self.t.root / "src/core/nul.c").unlink()

        # 2) Same-line valid TODO + invalid FIXME must be caught.
        self.t.write("src/core/mixed_todo.c", SPDX + "// TODO(T1-CORE-01) ok; FIXME later\n")
        self.assertFlags("src/core/mixed_todo.c:2: TODO/FIXME without task id")
        (self.t.root / "src/core/mixed_todo.c").unlink()

        # 3) sizeof(struct LnvAllocator) must be caught by RFC-0021 size rule.
        self.t.write("src/core/sz.c", SPDX + "int f(struct LnvAllocator *a){ return a->size < sizeof(struct LnvAllocator); }\n")
        self.assertFlags("src/core/sz.c:2: compares .size/->size against sizeof(LnvAllocator)")
        (self.t.root / "src/core/sz.c").unlink()

        # 4) not_implemented.py must scan .m/.cpp and catch same-line comparison + return.
        self.t.write("docs/status/feature-matrix.md", "## 未实现登记\n| 函数 |\n|---|\n")
        self.t.write("src/core/apple.m", SPDX + "int apple_stub(int r){\n if (r == LNV_ERR_NOT_IMPLEMENTED) return LNV_ERR_NOT_IMPLEMENTED;\n return 0;\n}\n")
        self.assertFlags("apple_stub returns LNV_ERR_NOT_IMPLEMENTED")
        (self.t.root / "src/core/apple.m").unlink()
        (self.t.root / "docs/status/feature-matrix.md").unlink()

    def test_fuzz_ci_ignores_earlier_unrelated_for_t_loop(self):
        # 15-tools.md #18: an earlier `for t in ...; do` in ci.yml must not hijack check_fuzz_ci.
        self.t.write("tests/fuzz/fuzz_alpha.c", SPDX + "int LLVMFuzzerTestOneInput(void){return 0;}\n")
        self.t.write("tests/fuzz/corpus/alpha/seed.bin", "x")
        self.t.write(
            ".github/workflows/ci.yml",
            "jobs:\n"
            "  prep:\n"
            "    steps:\n"
            "      - run: |\n"
            "          for t in unrelated1 unrelated2; do\n"
            "            echo $t\n"
            "          done\n"
            "  fuzz:\n"
            "    steps:\n"
            "      - name: Run fuzzers\n"
            "        run: |\n"
            "          for t in alpha; do\n"
            "            echo $t\n"
            "          done\n",
        )
        self.assertEqual(self.t.errors(), [])

    def test_check_media_zero_link_fail_closed_sentinels(self):
        # 15-tools.md #5: no-arg, empty map, and non-PE binary must all fail non-zero.
        import check_media_zero_link as cmzl
        self.assertNotEqual(cmzl.main([]), 0)
        empty_map = self.t.write("out/empty.map", "")
        self.assertNotEqual(cmzl.main(["--map", str(empty_map)]), 0)
        garbage_map = self.t.write("out/garbage.map", "no lunivect symbols here\n")
        self.assertNotEqual(cmzl.main(["--map", str(garbage_map)]), 0)
        fake_pe = self.t.write("out/fake.dll", "not-a-pe")
        with self.assertRaises(ValueError):
            cmzl.parse_pe_imports(fake_pe)

    def test_check_install_smoke_negative_guards_fail_when_missing(self):
        # 15-tools.md #11: missing SDL3 guard when Platform=ON must raise instead of silently skipping.
        import check_install_smoke as cis
        cfg = self.t.write("prefix/lib/cmake/Lunivect/LunivectConfig.cmake", "# empty config\n")
        with self.assertRaises(RuntimeError):
            cis.run_negative_config_checks(
                self.t.root / "prefix", cfg, self.t.root / "work", {"LNV_ENABLE_PLATFORM": "ON"}
            )

    # ---- check 15: per-file known issues under docs/known-issues/ ------------------------------

    def test_known_issues_per_file_check_integration(self):
        self.t.write(
            "docs/known-issues/KI-001.md",
            "# KI-001\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nValid entry\n",
        )
        self.t.write(
            "KNOWN_ISSUES.md",
            "# 已知问题\n\n| ID | 描述 | 影响 | 状态 | 登记 |\n|---|---|---|---|---|\n"
            "| KI-001 | Valid entry | core | open | 2026-12-15 |\n",
        )
        self.assertEqual(self.t.errors(), [])

        # Heading mismatch is caught through check_repo.py.
        self.t.write(
            "docs/known-issues/KI-002.md",
            "# KI-003\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nMismatch\n",
        )
        self.assertFlags("docs/known-issues/KI-002.md: filename stem 'KI-002' does not match heading 'KI-003'")
        (self.t.root / "docs/known-issues/KI-002.md").unlink()

        # Table referencing missing KI file is caught through check_repo.py.
        self.t.write(
            "KNOWN_ISSUES.md",
            "# 已知问题\n\n| ID | 描述 | 影响 | 状态 | 登记 |\n|---|---|---|---|---|\n"
            "| KI-001 | Valid entry | core | open | 2026-12-15 |\n"
            "| KI-099 | Missing | core | open | 2026-12-15 |\n",
        )
        self.assertFlags("KNOWN_ISSUES.md: 'KI-099' appears in snapshot table but has no entry file")

    def test_stable_doc_tags_rule(self):
        self.t.write(
            "include/lunivect/core/sample.h",
            "/* SPDX-License-Identifier: MIT\n * @stability stable\n */\n"
            "/** Missing tags. */\n"
            "LNV_API void lnv_missing_tags(void);\n",
        )
        self.assertFlags("missing doc tag(s): @thread, @ownership, @return")

        self.t.write(
            "include/lunivect/core/sample.h",
            "/* SPDX-License-Identifier: MIT\n * @stability stable\n */\n"
            "/** Complete. @thread any-thread @ownership None. @return None. */\n"
            "LNV_API void lnv_missing_tags(void);\n",
        )
        self.assertEqual(self.t.errors(), [])

    # ---- check 16: linux-clang-fuzz keeps fuzzer-no-link coverage instrumentation ---------------

    def test_fuzz_preset_requires_coverage_instrumentation(self):
        self.t.write(
            "CMakePresets.json",
            json.dumps({
                "configurePresets": [
                    {
                        "name": "linux-clang-fuzz",
                        "cacheVariables": {"LNV_FUZZ": "ON", "LNV_SANITIZE": "address;undefined"},
                    }
                ]
            }),
        )
        self.assertFlags("CMakePresets.json: linux-clang-fuzz LNV_SANITIZE='address;undefined' missing fuzzer-no-link")
        self.t.write(
            "CMakePresets.json",
            json.dumps({
                "configurePresets": [
                    {
                        "name": "linux-clang-fuzz",
                        "cacheVariables": {
                            "LNV_FUZZ": "ON",
                            "LNV_SANITIZE": "fuzzer-no-link;address;undefined",
                        },
                    }
                ]
            }),
        )
        self.assertEqual(self.t.errors(), [])

    # ---- check 18: versioned Lnv*Desc structs provide *_default() / *_init() --------------------

    def test_desc_defaults_rule(self):
        self.t.write(
            "include/lunivect/core/sample_desc.h",
            "/* SPDX-License-Identifier: MIT\n * @stability stable\n */\n"
            "typedef struct LnvSampleDesc { uint32_t size; uint32_t flags; } LnvSampleDesc;\n",
        )
        self.assertFlags("missing inline helper 'lnv_sample_desc_default(void)'")

        self.t.write(
            "include/lunivect/core/sample_desc.h",
            "/* SPDX-License-Identifier: MIT\n * @stability stable\n */\n"
            "typedef struct LnvSampleDesc { uint32_t size; uint32_t flags; } LnvSampleDesc;\n"
            "LNV_INLINE LnvSampleDesc lnv_sample_desc_default(void) { LnvSampleDesc d; d.size = sizeof(d); d.flags = 0u; return d; }\n",
        )
        self.assertEqual(self.t.errors(), [])

    def test_every_struct_with_a_size_comes_from_a_function(self):
        struct = ("/* SPDX-License-Identifier: MIT\n * @stability stable\n */\n"
                  "typedef struct LnvGpuYuvFrame {\n    uint32_t size; /* of it */\n    uint32_t flags;\n} LnvGpuYuvFrame;\n")
        self.t.write("include/lunivect/core/sample.h", struct)
        self.assertFlags("add 'lnv_gpu_yuv_frame_default(void)'")
        # A function that takes one does not make one.
        self.t.write("include/lunivect/core/sample.h", struct + "LNV_INLINE bool lnv_is_it(const LnvGpuYuvFrame *f) { return f->flags != 0u; }\n")
        self.assertFlags("add 'lnv_gpu_yuv_frame_default(void)'")
        self.t.write("include/lunivect/core/sample.h",
                     struct + "LNV_INLINE LnvGpuYuvFrame lnv_gpu_yuv_frame_default(void) { LnvGpuYuvFrame f = {sizeof(f), 0u}; return f; }\n")
        self.assertEqual(self.t.errors(), [])
        self.t.write("include/lunivect/core/sample.h", struct.replace("LnvGpuYuvFrame", "LnvPresentInfo"))
        self.assertEqual(self.t.errors(), [])

    # ---- check 17: docs/status/parity/*.md symbol and task ID verification ----------------------

    def test_parity_tables_rule(self):
        self.t.write(
            "include/lunivect/core/base.h",
            "/* SPDX-License-Identifier: MIT */\n"
            "typedef struct LnvRealThing { int x; } LnvRealThing;\n",
        )
        self.t.write(
            "TASKS.md",
            "| ID | 任务 | 依赖 | 状态 |\n|---|---|---|---|\n"
            "| T5-PAR-01 | Sample task | — | not started |\n",
        )
        self.t.write(
            "docs/rfc/0001-sample.md",
            "# RFC-0001\n",
        )
        self.t.write(
            "docs/status/parity/qt6.md",
            "# Parity\n\n"
            "| 模块 | 定位 | 状态 | 依据 | 备注 |\n"
            "| :--- | :--- | :--- | :--- | :--- |\n"
            "| Core | base | implemented | `LnvRealThing` | ok |\n"
            "| Net | http | planned | `T5-PAR-01` | ok |\n"
            "| Spec | rfc | planned | `docs/rfc/0001-sample.md` | ok |\n"
            "| Web | webview | n/a | — | forbidden by AGENTS |\n"
            "| Gap | extra | gap | `T5-PAR-01` | pending |\n",
        )
        self.assertEqual(self.t.errors(), [])

        # Unknown symbol in implemented row.
        self.t.write(
            "docs/status/parity/qt6.md",
            "| 模块 | 定位 | 状态 | 依据 | 备注 |\n"
            "| --- | --- | --- | --- | --- |\n"
            "| Core | base | implemented | `LnvFakeMissing` | ok |\n",
        )
        self.assertFlags("unknown symbol 'LnvFakeMissing'")

        # Missing symbol citation in implemented row.
        self.t.write(
            "docs/status/parity/qt6.md",
            "| 模块 | 定位 | 状态 | 依据 | 备注 |\n"
            "| --- | --- | --- | --- | --- |\n"
            "| Core | base | implemented | none | ok |\n",
        )
        self.assertFlags("parity row 'implemented' must cite at least one")

        # Unknown task ID in planned row.
        self.t.write(
            "docs/status/parity/qt6.md",
            "| 模块 | 定位 | 状态 | 依据 | 备注 |\n"
            "| --- | --- | --- | --- | --- |\n"
            "| Net | http | planned | `T9-NOPE-99` | ok |\n",
        )
        self.assertFlags("unknown task 'T9-NOPE-99'")

        # n/a without reason.
        self.t.write(
            "docs/status/parity/qt6.md",
            "| 模块 | 定位 | 状态 | 依据 | 备注 |\n"
            "| --- | --- | --- | --- | --- |\n"
            "| Web | webview | n/a | — | — |\n",
        )
        self.assertFlags("parity row 'n/a' must provide a reason")

        # Invalid status.
        self.t.write(
            "docs/status/parity/qt6.md",
            "| 模块 | 定位 | 状态 | 依据 | 备注 |\n"
            "| --- | --- | --- | --- | --- |\n"
            "| Core | base | partial | `LnvRealThing` | ok |\n",
        )
        self.assertFlags("invalid parity status 'partial'")

    def test_ext_modules(self):
        # Each header and each folder below ext/ is a module of its own.
        self.assertEqual(check_repo.header_module("ext/model_import.h"), "ext_model_import")
        self.assertEqual(check_repo.header_module("platform_ios.h"), "app")
        self.assertEqual(check_repo.header_module("platform_android.h"), "platform")
        self.assertEqual(check_repo.owner_of(("include", "lunivect", "ext", "model_import.h")), ("ext_model_import", None))
        self.assertEqual(check_repo.owner_of(("src", "ext", "unknown_sub", "foo.c")), ("ext_unknown_sub", None))

    def test_drag_zero_link_suite(self):
        import test_check_drag_zero_link
        suite = unittest.defaultTestLoader.loadTestsFromModule(test_check_drag_zero_link)
        result = unittest.TestResult()
        suite.run(result)
        self.assertTrue(result.wasSuccessful(), f"test_check_drag_zero_link failed: {result.errors + result.failures}")

    def test_unused_parts_suite(self):
        import test_check_unused_parts
        result = unittest.TestResult()
        unittest.defaultTestLoader.loadTestsFromModule(test_check_unused_parts).run(result)
        self.assertGreater(result.testsRun, 0)
        self.assertTrue(result.wasSuccessful(), f"test_check_unused_parts failed: {result.errors + result.failures}")

    def test_svg_symbols_suite(self):
        import test_check_svg_symbols
        result = unittest.TestResult()
        unittest.defaultTestLoader.loadTestsFromModule(test_check_svg_symbols).run(result)
        self.assertGreater(result.testsRun, 0)
        self.assertTrue(result.wasSuccessful(), f"test_check_svg_symbols failed: {result.errors + result.failures}")

    def test_app_suite(self):
        import test_check_app
        result = unittest.TestResult()
        unittest.defaultTestLoader.loadTestsFromModule(test_check_app).run(result)
        self.assertGreater(result.testsRun, 0)
        self.assertTrue(result.wasSuccessful(), f"test_check_app failed: {result.errors + result.failures}")

    # ---- check 19: per-file decisions under docs/decisions/ and DECISIONS.md date cutoff ------

    def test_decisions_split_rule(self):
        # Valid README and entry file with exact date/who/decision first line.
        self.t.write("docs/decisions/README.md", "# Decisions\n")
        self.t.write(
            "docs/decisions/2026-12-23-T5-TEST-sample.md",
            "2026-12-23 · Claude（架构）：Sample decision summary.\n\nDetails.\n",
        )
        # Entry with optional bullet prefix and '·' separator also passes.
        self.t.write(
            "docs/decisions/2026-12-23-T5-TEST-alt.md",
            "- 2026-12-23 · 负责人 · Another decision.\n",
        )
        # Any number of entries dated 2026-12-22 or earlier passes regardless of merge order.
        self.t.write(
            "DECISIONS.md",
            "# Decisions\n\n"
            "- 2026-12-01 · 负责人：old entry.\n"
            "- 2026-12-22 · Claude：in-flight entry A.\n"
            "- 2026-12-22 · Claude：in-flight entry B.\n"
            "- 2026-12-22 · Claude：in-flight entry C.\n\n"
            "> 2026-12-23 起的新决定见 docs/decisions/。\n",
        )
        self.assertEqual(self.t.errors(), [])

        # Invalid filename is caught.
        self.t.write(
            "docs/decisions/bad-name.md",
            "2026-12-23 · Claude：Valid first line.\n",
        )
        self.assertFlags("docs/decisions/bad-name.md: invalid decision filename")
        (self.t.root / "docs/decisions/bad-name.md").unlink()

        # Invalid first line is caught.
        self.t.write(
            "docs/decisions/2026-12-23-T5-TEST-badline.md",
            "# Missing separator\n",
        )
        self.assertFlags("docs/decisions/2026-12-23-T5-TEST-badline.md: first line must match")
        (self.t.root / "docs/decisions/2026-12-23-T5-TEST-badline.md").unlink()

        # Adding an entry dated 2026-12-23 or later to DECISIONS.md is caught.
        self.t.write(
            "DECISIONS.md",
            "# Decisions\n\n"
            "- 2026-12-22 · Claude：still allowed.\n"
            "- 2026-12-23 · Claude：Should be in docs/decisions/.\n",
        )
        self.assertFlags("DECISIONS.md:4: decision entry dated 2026-12-23")

    # ---- check 20: a property is set with its own type (KI-2044) -------------------------------

    def test_hlsl_components(self):
        head = "// SPDX-License-Identifier: MIT\n"
        self.t.write("src/core/ok.hlsl", head + "// not [i >> 2][i & 3]\nfloat a = v[i >> 2].x + w[j][0] + w[j][ 3u ] + u[k[i]];\n/* a[i]\n [j] */\n[[vk::a]] [[vk::b(0)]] int c;\n")
        self.assertEqual(self.t.errors(), [])
        self.t.write("src/core/bad.hlsli", head + "float a = v[i >> 2][i & 3];\nfloat b = v[0] [j];\n")
        found = self.t.errors()
        self.assertEqual(len(found), 2, found)
        self.assertIn("bad.hlsli:2: a component picked by a variable", found[0])
        self.assertIn("bad.hlsli:3: a component picked by a variable", found[1])

    def test_property_types(self):
        mods = json.loads(json.dumps(MODULES))
        mods["modules"]["ui"] = {"target": "Lunivect::UI", "deps": ["render2d"]}
        self.t.write("tools/checks/modules.json", json.dumps(mods))
        self.t.write(
            "include/lunivect/ui_widgets.h",
            SPDX + "#define LNV_PROP_CORNER_RADIUS 20u /* CornerRadii · Control */\n"
                   "#define LNV_PROP_FOREGROUND 32u /* Color · Control */\n"
                   "#define LNV_PROP_OPACITY 21u /* Float · Node */\n",
        )
        self.t.write(
            "src/ui/ok.c",
            SPDX + "void f(LnvUi *ui, LnvNode n) {\n"
                   "    (void)lnv_node_set_float(ui, g(n, 1), LNV_PROP_OPACITY, 1.0f);\n"
                   "    (void)lnv_node_set_float(ui, n, prop, 1.0f); /* lnv_node_set_int(ui, n, LNV_PROP_OPACITY, 1) */\n"
                   "    v.type = LNV_VALUE_BRUSH;\n"
                   "    v.type = LNV_VALUE_CORNER_RADII;\n"
                   "    (void)lnv_node_set(ui, n, LNV_PROP_CORNER_RADIUS, &v);\n"
                   "    v = lnv_value_float(1.0f);\n"
                   "    (void)lnv_node_set(ui, n, LNV_PROP_OPACITY, &v);\n"
                   "    v = other;\n"
                   "    (void)lnv_node_set(ui, n, LNV_PROP_CORNER_RADIUS, &v);\n}\n"
                   "void h(LnvUi *ui, LnvNode n, LnvValue v) {\n"
                   "    (void)lnv_node_set(ui, n, LNV_PROP_CORNER_RADIUS, &v);\n}\n",
        )
        self.assertEqual(self.t.errors(), [])
        self.t.write(
            "src/ui/bad.c",
            SPDX + "void f(LnvUi *ui, LnvNode n) {\n"
                   "    (void)lnv_node_set_float(ui, g(n, 1),\n        LNV_PROP_CORNER_RADIUS, 4.0f);\n"
                   "    v.type = LNV_VALUE_BRUSH;\n"
                   "    v.u.brush = lnv_paint_solid(c);\n"
                   "    (void)lnv_node_set(ui, n, LNV_PROP_FOREGROUND, &v);\n"
                   "    v = lnv_value_float(1.0f);\n"
                   "    (void)lnv_node_set(ui, n, LNV_PROP_FOREGROUND, &v);\n}\n",
        )
        self.assertFlags("src/ui/bad.c:3: LNV_PROP_CORNER_RADIUS is a CornerRadii, and is never set to a Float")
        self.assertFlags("src/ui/bad.c:7: LNV_PROP_FOREGROUND is a Color, and is never set to a Brush")
        self.assertFlags("src/ui/bad.c:9: LNV_PROP_FOREGROUND is a Color, and is never set to a Float")

    def test_event_routes(self):
        mods = json.loads(json.dumps(MODULES))
        mods["modules"]["ui"] = {"target": "Lunivect::UI", "deps": ["render2d"]}
        self.t.write("tools/checks/modules.json", json.dumps(mods))
        self.t.write("src/ui/ui_registry.c", SPDX + 'static const E e[] = {\n    {"onKeyDown", LNV_UI_EVENT_KEY_DOWN, LNV_ROUTING_TUNNEL_BUBBLE},\n'
                                                    '    {"onTimer", LNV_UI_EVENT_TIMER, LNV_ROUTING_DIRECT},\n};\n')
        self.t.write("metadata/widgets/Button.json", '{"events": [{"name": "onDoubleClick", "routing": "bubble"}]}\n')
        good = ("#define LNV_UI_EVENT_KEY_DOWN 8u     /* preview, bubbles; event->input->u.key */\n"
                "#define LNV_UI_EVENT_DOUBLE_CLICK 15u /* bubbles; args: LnvClickEventArgs */\n")
        self.t.write("include/lunivect/ui.h", SPDX + good + "#define LNV_UI_EVENT_TIMER 23u /* only the node itself */\n")
        self.assertEqual(self.t.errors(), [])
        self.t.write("include/lunivect/ui.h", SPDX + good + "#define LNV_UI_EVENT_TIMER 23u /* bubbles */\n")
        self.assertFlags("ui.h:4: LNV_UI_EVENT_TIMER: the comment behind it says 'bubbles', but it is registered as 'only the node itself'")
        self.t.write("include/lunivect/ui.h", SPDX + good + "#define LNV_UI_EVENT_TIMER 23u\n")
        self.assertFlags("ui.h:4: LNV_UI_EVENT_TIMER: the comment behind it says ''")
        self.t.write("include/lunivect/ui.h", SPDX + good + "#define LNV_UI_EVENT_OTHER 24u /* bubbles */\n")
        self.assertFlags("ui.h:4: LNV_UI_EVENT_OTHER is registered neither in")

    def test_sized_structs(self):
        self.t.write("include/lunivect/core.h", SPDX + "typedef struct LnvCaps {\n    uint32_t size; /* = sizeof */\n    int a;\n} LnvCaps;\n"
                     "LNV_INLINE LnvCaps lnv_caps_init(void) { LnvCaps c = {8u, 0}; return c; }\n")
        self.t.write("src/core/caps.c", SPDX + "LnvResult lnv_caps_get(int d, LnvCaps *out)\n{\n    if (out->size < 4u) return 1;\n    return d;\n}\n"
                                               "LnvResult lnv_caps_all(LnvCaps *out)\n{\n    memset(out, 0, sizeof(*out));\n    out->size = 8u;\n    return 0;\n}\n")
        use = SPDX + "static int f(void)\n{\n    LnvCaps caps%s;\n%s    return lnv_caps_get(g(1), &caps) != 0;\n}\n"
        for init, more in ((" = lnv_caps_init()", ""), ("", "    memset(&caps, 0, sizeof(caps));\n"), ("", "    caps.size = 8u;\n"),
                           ("", "    lnv_caps_all(&caps);\n"), ("", "    if (helper_(&caps)) ")):
            self.t.write("src/core/use.c", use % (init, more))
            self.assertEqual(self.t.errors(), [], (init, more))
        self.t.write("src/core/use.c", use % ("", "    if (d) "))
        self.assertFlags("src/core/use.c:4: caps goes to lnv_caps_get with whatever was in its `size`")

    def test_macros_of_two_files(self):
        one, two = "src/core/one.c", "src/core/two.c"
        self.t.write(one, SPDX + "#define LNV_ONE_ 1u  /* a */\n#if defined(_WIN32)\n#  define LNV_SAME_(a) \\\n    (a)\n#endif\n")
        self.t.write(two, SPDX + "#define LNV_ONE_ 1u\n#define LNV_SAME_(a) (a)\n")
        self.assertEqual(self.t.errors(), [])
        self.t.write(two, SPDX + "#if defined(__APPLE__)\n#  define LNV_ONE_(what) f_##what\n#endif\n")
        self.assertFlags("src/core/one.c, src/core/two.c: LNV_ONE_ is a macro in each of them, and not the same")
        self.t.write(two, SPDX + "#define LNV_ONE_ 2u\n#undef LNV_ONE_\n")
        self.assertEqual(self.t.errors(), [])

    def test_property_without_a_type(self):
        mods = json.loads(json.dumps(MODULES))
        mods["modules"]["ui"] = {"target": "Lunivect::UI", "deps": ["render2d"]}
        self.t.write("tools/checks/modules.json", json.dumps(mods))
        header = "#define LNV_PROP_OPACITY 21u /* Float · Node */\n#define LNV_PROP_SEVERITY 133u /* Unused · no widget has it */\n"
        values = "/* ==== Built-in enum property values ==== */\n#define LNV_PROP_VARIANT_PRIMARY 0u\n"
        self.t.write("include/lunivect/ui_widgets.h", SPDX + header + values)
        self.assertEqual(self.t.errors(), [])
        self.t.write("include/lunivect/ui_widgets.h", SPDX + header + "#define LNV_PROP_DURATION_MS 126u\n" + values)
        self.assertFlags("include/lunivect/ui_widgets.h:4: LNV_PROP_DURATION_MS has no type in a comment behind it")
        self.t.write("include/lunivect/ui_widgets.h", SPDX + header + values)
        self.t.write("src/ui/bad.c", SPDX + "void f(LnvUi *ui, LnvNode n) {\n    (void)lnv_node_set_enum(ui, n, LNV_PROP_SEVERITY, 1u);\n}\n")
        self.assertFlags("src/ui/bad.c:3: no widget has LNV_PROP_SEVERITY")

if __name__ == "__main__":
    unittest.main(verbosity=2)
