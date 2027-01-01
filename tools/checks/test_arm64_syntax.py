"""Self-test of arm64_syntax.py: what it makes of the commands of a build. No compiler is needed. SPDX-License-Identifier: MIT"""
import os
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import arm64_syntax  # noqa: E402

CL = '"C:\\Program Files\\VS\\cl.exe" /nologo -DNAME=\\"x\\" -I"D:\\with space" /external:I D:\\sdk /O2 /MDd /RTC1 /std:c17 /arch:AVX2 /Zc:preprocessor ' \
     '/showIncludes /Fobuild\\a.obj /FdX.pdb -c '


def command(file, line=None):
    return {"directory": arm64_syntax.ROOT, "file": file, "command": (line or CL) + file}


class Arm64Syntax(unittest.TestCase):
    def test_words(self):
        self.assertEqual(arm64_syntax.words_of('a "b c" -D\\"q\\" "" d'), ["a", "b c", '-D"q"', "", "d"])

    def test_keeps_what_the_source_means(self):
        args, _ = arm64_syntax.jobs_of([command("src/core/a.c")])["src/core/a.c"]
        self.assertEqual(args[0], "--target=arm64-pc-windows-msvc")
        for kept in ('-DNAME="x"', "-ID:\\with space", "/std:c17", "D:\\sdk", "-Werror"):
            self.assertIn(kept, args)
        for gone in ("/O2", "/MDd", "/RTC1", "/arch:AVX2", "/Zc:preprocessor", "-c", "/showIncludes"):
            self.assertNotIn(gone, args)
        self.assertFalse([a for a in args if a.startswith(("/Fo", "/Fd"))])

    def test_which_files(self):
        jobs = arm64_syntax.jobs_of([
            command("src/core/a.c"), command("src/core/a.c"), command("third_party/b/b.c"), command("src/c.rc", "rc.exe "), command("src/d.c", "python.exe ")])
        self.assertEqual(sorted(jobs), ["src/core/a.c", "third_party/b/b.c"])
        self.assertIn("/w", jobs["third_party/b/b.c"][0])           # not our warnings

    def test_what_the_compiler_says(self):
        say = "import sys; print('a.c(1,2): error: no such thing'); print('note'); sys.exit(1)"
        name, code, lines = arm64_syntax.look_at(sys.executable, ("a.c", (["-c", say], os.getcwd())))
        self.assertEqual((name, code, lines), ("a.c", 1, ["a.c(1,2): error: no such thing"]))


if __name__ == "__main__":
    unittest.main()
