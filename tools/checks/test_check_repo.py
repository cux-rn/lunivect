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

    def errors(self):
        return check_repo.run_checks(self.root)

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


if __name__ == "__main__":
    unittest.main(verbosity=2)
