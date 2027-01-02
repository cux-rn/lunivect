#!/usr/bin/env python3
"""Self-test of migrate.py, and a look at the real table.
SPDX-License-Identifier: MIT
"""
import contextlib
import io
import json
import pathlib
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import migrate  # noqa: E402


class MigrateTest(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self._td.name)

    def tearDown(self):
        self._td.cleanup()

    def table(self, *groups):
        p = self.dir / "table.json"
        p.write_text(json.dumps({"groups": list(groups)}), encoding="utf-8")
        return p

    def change(self, text, *groups):
        """The text afterwards, and the places to look at. A second run finds nothing more to change."""
        loaded = migrate.load_table(self.table(*groups))
        f = migrate.File(loaded, "a.c", text)
        new = f.run()
        again = migrate.File(loaded, "a.c", new)
        self.assertEqual(again.run(), new)
        self.assertEqual(again.changes, [])
        return new, [(line, what) for line, _, what in sorted(f.looks)]

    def refuse(self, *groups):
        with self.assertRaises(migrate.TableError) as e:
            migrate.load_table(self.table(*groups))
        return str(e.exception)

    def test_names(self):
        g = {"id": "C5", "names": {"lnv_pak_destroy": "lnv_pak_close", "LNV_OLD": "LNV_NEW"}}
        new, looks = self.change('lnv_pak_destroy(p); /* not my_lnv_pak_destroy or lnv_pak_destroyed */ f("lnv_pak_destroy", LNV_OLD);\n', g)
        self.assertEqual(new, 'lnv_pak_close(p); /* not my_lnv_pak_destroy or lnv_pak_destroyed */ f("lnv_pak_close", LNV_NEW);\n')
        self.assertEqual(looks, [])

    def test_a_new_name_that_is_the_old_one_of_something_else(self):
        """The old lnv_caps goes, and what was lnv_caps_ex gets its name: the one place is listed and the other one renamed."""
        g = {"id": "B1", "names": {"lnv_caps_ex": "lnv_caps"}, "look": {"lnv_caps": "has a `size` now"}}
        new, looks = self.change("lnv_caps(p, &old);\nlnv_caps_ex(p, &caps);\n", g)
        self.assertEqual(new, "lnv_caps(p, &old);\nlnv_caps(p, &caps);\n")
        self.assertEqual(looks, [(1, "lnv_caps: has a `size` now")])

    def test_calls(self):
        g = {"id": "C4", "calls": {"lnv_raise": {"count": 2, "to": "{1}"}, "lnv_wait": {"count": 3, "to": "{0}, {2} * LNV_NS_PER_MS"}}}
        for old, want in (
                ("lnv_raise(platform, w);", "lnv_raise(w);"),
                ("lnv_raise(app(a, b), w[i, 2]);", "lnv_raise(w[i, 2]);"),
                ('lnv_raise(p /* a, b */, get(")", \',\'));', 'lnv_raise(get(")", \',\'));'),
                ("lnv_raise(\n    p,\n    w);", "lnv_raise(\n    w);"),
                ("lnv_wait(s, x, 5u);", "lnv_wait(s, 5u * LNV_NS_PER_MS);"),
                ("lnv_wait(s,\n         x,\n         5u\n);", "lnv_wait(s,\n         5u * LNV_NS_PER_MS\n);"),
                ("lnv_raise(p, lnv_raise(p, w));", "lnv_raise(lnv_raise(w));"),
                ("my_lnv_raise(p, w);", "my_lnv_raise(p, w);"),
                ("fn = lnv_raise;", "fn = lnv_raise;")):
            new, looks = self.change(old + "\n", g)
            self.assertEqual((new, looks), (want + "\n", []), old)

    def test_a_call_that_is_not_as_expected(self):
        g = {"id": "C4", "calls": {"lnv_raise": {"count": 3, "to": "{1}"}}}
        text = "\nlnv_raise(a, b);\n#define R lnv_raise(a,\n"
        new, looks = self.change(text, g)
        self.assertEqual(new, text)
        self.assertEqual(looks, [(2, "lnv_raise: 3 arguments expected"), (3, "lnv_raise: 3 arguments expected")])

    def test_callbacks(self):
        g = {"id": "A7", "callbacks": {"LnvChangedFn": {"from": ["void *", "const LnvChange *", "uint32_t"], "to": [1, 2, 0]}}}
        new, looks = self.change(
            "static void on_change(void *user, const LnvChange *c, uint32_t n);\n"
            "static void other(void *user, LnvChange *c, uint32_t n);\n"
            "static void\non_more(void *user,\n        LnvChange const *c);\n"
            "static void on_change(void *user,\n                      const LnvChange *c,\n                      uint32_t n)\n{\n"
            "    other(user, c, n);\n    on_change(user, c, n - 1u);\n    return on_change(user, next(c, 1), 0u);\n}\n", g)
        self.assertEqual(
            new,
            "static void on_change(const LnvChange *c, uint32_t n, void *user);\n"
            "static void other(void *user, LnvChange *c, uint32_t n);\n"
            "static void\non_more(void *user,\n        LnvChange const *c);\n"
            "static void on_change(const LnvChange *c,\n                      uint32_t n,\n                      void *user)\n{\n"
            "    other(user, c, n);\n    on_change(c, n - 1u, user);\n    return on_change(next(c, 1), 0u, user);\n}\n")
        self.assertEqual(looks, [])

    def test_a_callback_of_types_that_many_functions_have(self):
        """An allocator has the same types as the body of a parallel loop, and must be left alone."""
        g = {"id": "A7", "callbacks": {"LnvRangeFn": {"from": ["void *", "size_t", "size_t"], "to": [1, 2, 0], "near": ["lnv_parallel_for", "LnvRangeFn"]}}}
        text = ("static void work(void *user, size_t begin, size_t end)\n{\n}\n"
                "static void *grab(void *user, size_t size, size_t align)\n{\n    lnv_parallel_for(p,\n        9u, work, NULL);\n}\n")
        new, looks = self.change(text, g)
        self.assertEqual(new, text.replace("work(void *user, size_t begin, size_t end)", "work(size_t begin, size_t end, void *user)"))
        self.assertEqual(looks, [(4, "grab: is this a LnvRangeFn? It has the types of one")])
        other = "static void *grab(void *user, size_t size, size_t align);\nLnvAllocator a;\n"
        self.assertEqual(self.change(other, g), (other, []))

    def test_look(self):
        new, looks = self.change("a\nn = lnv_get(b);\n", {"id": "A1", "look": {"lnv_get": "gives the needed length"}})
        self.assertEqual((new, looks), ("a\nn = lnv_get(b);\n", [(2, "lnv_get: gives the needed length")]))

    def test_tables_that_are_refused(self):
        self.assertIn("two new names", self.refuse({"id": "A", "names": {"a": "b"}}, {"id": "B", "names": {"a": "c"}}))
        self.assertIn("two groups", self.refuse({"id": "A"}, {"id": "A"}))
        self.assertIn("not a change", self.refuse({"id": "A", "names": {"a": "a"}}))
        self.assertIn("second run", self.refuse({"id": "A", "calls": {"f": {"count": 2, "to": "{1}, {0}"}}}))
        self.assertIn("nobody can tell", self.refuse({"id": "A", "callbacks": {"F": {"from": ["void *", "void *"], "to": [1, 0], "near": ["f"]}}}))
        self.assertIn("any function", self.refuse({"id": "A", "callbacks": {"F": {"from": ["void *", "int"], "to": [1, 0]}}}))
        self.assertIn("every parameter once", self.refuse({"id": "A", "callbacks": {"F": {"from": ["int", "void *"], "to": [1, 1]}}}))

    def run_main(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = migrate.main([str(a) for a in args])
        return rc, out.getvalue(), err.getvalue()

    def test_files(self):
        table = self.table({"id": "C5", "names": {"lnv_a": "lnv_b"}}, {"id": "C6", "names": {"lnv_c": "lnv_d"}})
        src = self.dir / "src"
        (src / "third_party").mkdir(parents=True)
        mixed = "int a = lnv_a;\r\nint b = lnv_c;\n// \u56fe".encode("utf-8") + b"\xff\r\n"
        for name in ("a.c", "third_party/a.c", "a.bin"):
            (src / name).write_bytes(mixed)
        rc, out, _ = self.run_main(src, "--table", table)
        self.assertEqual(rc, 0)
        self.assertIn("a.c:1: [C5] lnv_a -> lnv_b", out)
        self.assertIn("2 changes in 1 of 1 files, nothing written; 0 places", out)
        self.assertEqual((src / "a.c").read_bytes(), mixed)
        self.assertEqual(self.run_main(src, "--table", table, "--only", "C6", "--write")[0], 0)
        self.assertEqual((src / "a.c").read_bytes(), mixed.replace(b"lnv_c", b"lnv_d"))
        self.run_main(src, "--table", table, "--write")
        self.assertEqual((src / "a.c").read_bytes(), mixed.replace(b"lnv_c", b"lnv_d").replace(b"lnv_a", b"lnv_b"))
        self.assertEqual((src / "third_party" / "a.c").read_bytes(), mixed)
        self.assertEqual((src / "a.bin").read_bytes(), mixed)
        self.assertIn("0 changes in 0 of 1 files", self.run_main(src, "--table", table, "--write")[1])

    def test_wrong_use(self):
        table = self.table({"id": "C5", "names": {"lnv_a": "lnv_b"}})
        self.assertEqual(self.run_main(self.dir / "none", "--table", table)[0], 2)
        rc, _, err = self.run_main(self.dir, "--table", table, "--only", "C5,C7")
        self.assertEqual((rc, err), (2, "migrate: no such group: C7\n"))
        self.assertEqual(self.run_main(self.dir, "--table", self.dir / "none.json")[0], 2)


if __name__ == "__main__":
    unittest.main()
