#!/usr/bin/env python3
"""Self-tests for tools/docs/check_guides.py (TR-DOC-01).
SPDX-License-Identifier: MIT
"""
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_guides as cg  # noqa: E402


def _make_mini_repo(root: pathlib.Path) -> None:
    (root / "CMakePresets.json").write_text(
        json.dumps(
            {
                "configurePresets": [{"name": "win-msvc-release"}],
                "buildPresets": [{"name": "win-msvc-release"}],
                "testPresets": [{"name": "win-msvc-release"}],
            }
        )
        + "\n",
        encoding="utf-8",
        newline="\n",
    )
    (root / "include" / "lunivect").mkdir(parents=True)
    (root / "include" / "lunivect" / "core.h").write_text(
        "typedef struct LnvContext LnvContext;\nconst char *lnv_version(void);\n",
        encoding="utf-8",
        newline="\n",
    )
    (root / "tools" / "demo").mkdir(parents=True)
    (root / "tools" / "demo" / "run.py").write_text(
        'ap.add_argument("--out")\n',
        encoding="utf-8",
        newline="\n",
    )
    (root / "docs" / "guides").mkdir(parents=True)
    (root / "docs" / "known-issues").mkdir(parents=True)
    (root / "docs" / "known-issues" / "KI-001.md").write_text("# KI-001\n", encoding="utf-8", newline="\n")
    (root / "docs" / "guides" / "01-test.md").write_text(
        "# Test\n```sh\ncmake --preset win-msvc-release\npython tools/demo/run.py --out dist\n```\n"
        '```c\n#include "lunivect/core.h"\n```\n',
        encoding="utf-8",
        newline="\n",
    )
    (root / "docs" / "guides" / "18-troubleshooting.md").write_text(
        "# 18. Troubleshooting\nSee KI-001.\n",
        encoding="utf-8",
        newline="\n",
    )
    (root / "SUPPORT.md").write_text(
        "# Support\nSee [18](docs/guides/18-troubleshooting.md) and `lnv_version()`.\n",
        encoding="utf-8",
        newline="\n",
    )


class CheckGuidesTests(unittest.TestCase):
    def test_clean_mini_repo_passes(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_mini_repo(root)
            self.assertEqual(cg.check_guides(root), [])

    def test_catches_bad_preset_flag_include_path_ki_and_support_api(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_mini_repo(root)
            (root / "docs" / "guides" / "01-test.md").write_text(
                "# Bad\n```sh\ncmake --preset no-such-preset\n"
                "python tools/demo/run.py --bogus-flag dist\n```\n"
                '```c\n#include "lunivect/no_such_header.h"\n```\n'
                "See `tools/demo/missing.py`.\n",
                encoding="utf-8",
                newline="\n",
            )
            (root / "docs" / "guides" / "18-troubleshooting.md").write_text(
                "# 18\nSee KI-9999.\n",
                encoding="utf-8",
                newline="\n",
            )
            (root / "SUPPORT.md").write_text(
                "# Support\nSee [broken](docs/missing.md) and `lnv_fake_api()`.\n",
                encoding="utf-8",
                newline="\n",
            )
            errs = "\n".join(cg.check_guides(root))
            self.assertIn("no-such-preset", errs)
            self.assertIn("--bogus-flag", errs)
            self.assertIn("lunivect/no_such_header.h", errs)
            self.assertIn("tools/demo/missing.py", errs)
            self.assertIn("KI-9999", errs)
            self.assertIn("broken relative link", errs)
            self.assertIn("lnv_fake_api", errs)

    def test_real_repo_passes(self):
        repo_root = pathlib.Path(__file__).resolve().parents[2]
        self.assertEqual(cg.check_guides(repo_root), [])


if __name__ == "__main__":
    unittest.main()
