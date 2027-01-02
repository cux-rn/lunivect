#!/usr/bin/env python3
"""Unit tests for tools/checks/check_app.py: what it must refuse. The rest of it runs in tools/checks/check_install_smoke.py.
SPDX-License-Identifier: MIT
"""
import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_app as guard

LINE = "=" * 78 + "\n"
MIT = "Permission is hereby granted, free of charge\n\n"


def notices(*titles, name=guard.WANT["name"], text=MIT):
    return f"{name} contains the following software.\n\n" + "".join(f"{LINE}{title} 1.0\n\n{text}" for title in titles)


class CheckAppTests(unittest.TestCase):
    def see(self, text, shared=False):
        with tempfile.TemporaryDirectory() as td:
            path = pathlib.Path(td) / "THIRD_PARTY_NOTICES.txt"
            path.write_text(text, encoding="utf-8")
            guard.notices(path, shared)

    def test_notices_of_what_is_in_it(self):
        self.see(notices("Lunivect", "Wuffs"))
        self.see(notices("Lunivect", "FreeType", "HarfBuzz", "Wuffs"), shared=True)

    def test_notices_too_few_or_too_many(self):
        for text, shared in ((notices("Lunivect"), False), (notices("Lunivect", "HarfBuzz", "Wuffs"), False), (notices("Lunivect", "Wuffs"), True),
                             (notices("Wuffs"), False), (notices("Lunivect", "Wuffs", text="\n"), False), (notices("Lunivect", "Wuffs", name="Other"), False)):
            with self.subTest(text=text[:60], shared=shared), self.assertRaises(RuntimeError):
                self.see(text, shared)

    def test_a_tool_that_is_not_there_or_says_no(self):
        with contextlib.redirect_stdout(io.StringIO()) as said:
            self.assertIsNone(guard.tool(["lnv-no-such-tool"], False))
            self.assertIn("left out", said.getvalue())
            with self.assertRaises(RuntimeError):
                guard.tool(["lnv-no-such-tool"], True)
            self.assertEqual(guard.tool([sys.executable, "-c", "print('fine')"], True), "fine")
            with self.assertRaisesRegex(RuntimeError, "says no"):
                guard.tool([sys.executable, "-c", "import sys; sys.exit('broken')"], False)

    def test_what_the_program_says_of_itself(self):
        code = "import sys; sys.stdout.reconfigure(encoding='utf-8'); print({!r})"
        right = "\n".join(f"{k}={guard.WANT[k]}" for k in ("id", "name", "version"))
        here = pathlib.Path(__file__).parent
        self.assertEqual(guard.output([sys.executable, "-c", code.format(right)], here)["id"], guard.WANT["id"])
        for wrong in (right.replace("1.20.3", "1.20"), right.replace("🎵", "?")):
            with self.assertRaisesRegex(RuntimeError, "lnv_app_info.h"):
                guard.output([sys.executable, "-c", code.format(wrong)], here)


if __name__ == "__main__":
    unittest.main()
