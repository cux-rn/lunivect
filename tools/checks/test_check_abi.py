#!/usr/bin/env python3
"""Self-tests for tools/checks/check_abi.py (T4S-ABI-01, ADR-0018 §2.3).

Every ABI rule is tested with a deliberate violation that must fail, plus additive/experimental
changes that must pass.
SPDX-License-Identifier: MIT
"""
import copy
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_abi  # noqa: E402


def make_api_schema():
    return {
        "x-modules": {
            "core": {
                "headers": ["lunivect/core/base.h"],
                "functions": [
                    {
                        "name": "lnv_result_name",
                        "header": "lunivect/core/base.h",
                        "signature": "LNV_API const char *lnv_result_name(LnvResult result);",
                        "stability": "stable",
                    },
                    {
                        "name": "lnv_build_info",
                        "header": "lunivect/core/base.h",
                        "signature": "LNV_API const char *lnv_build_info(void);",
                        "stability": "stable",
                    },
                ],
                "types": [
                    {"name": "LnvResult", "header": "lunivect/core/base.h", "stability": "stable"},
                ],
                "constants": [
                    {"name": "LNV_OK", "header": "lunivect/core/base.h", "value": "0", "stability": "stable"},
                    {"name": "LNV_ERR_IO", "header": "lunivect/core/base.h", "value": "-11", "stability": "stable"},
                ],
            },
            "media": {
                "headers": ["lunivect/media.h"],
                "functions": [
                    {
                        "name": "lnv_media_source_destroy",
                        "header": "lunivect/media.h",
                        "signature": "LNV_API void lnv_media_source_destroy(LnvMediaSource *src);",
                        "stability": "experimental",
                    },
                ],
                "types": [
                    {"name": "LnvMediaSource", "header": "lunivect/media.h", "stability": "experimental"},
                ],
                "constants": [
                    {"name": "LNV_MEDIA_MAX_TRACKS", "header": "lunivect/media.h", "value": "64u", "stability": "experimental"},
                ],
            },
        }
    }


class CheckAbiTest(unittest.TestCase):
    def test_clean_baseline_and_additive_changes_pass(self):
        schema = make_api_schema()
        base = check_abi.derive_from_api_schema(schema)
        self.assertEqual(check_abi.check_abi(base, base), [])

        # Adding a new stable function, new stable constant, and changing experimental APIs must pass.
        evolved = copy.deepcopy(schema)
        evolved["x-modules"]["core"]["functions"].append({
            "name": "lnv_new_1_1_helper",
            "header": "lunivect/core/base.h",
            "signature": "LNV_API int lnv_new_1_1_helper(void);",
            "stability": "stable",
        })
        evolved["x-modules"]["core"]["constants"].append({
            "name": "LNV_ERR_NEW_1_1",
            "header": "lunivect/core/base.h",
            "value": "-19",
            "stability": "stable",
        })
        evolved["x-modules"]["media"]["functions"].clear()
        evolved["x-modules"]["media"]["constants"][0]["value"] = "128u"
        curr = check_abi.derive_from_api_schema(evolved)
        self.assertEqual(check_abi.check_abi(base, curr), [])

    def test_violation_1_deleted_stable_function(self):
        schema = make_api_schema()
        base = check_abi.derive_from_api_schema(schema)
        broken = copy.deepcopy(schema)
        broken["x-modules"]["core"]["functions"] = [
            f for f in broken["x-modules"]["core"]["functions"] if f["name"] != "lnv_build_info"
        ]
        errs = check_abi.check_abi(base, check_abi.derive_from_api_schema(broken))
        self.assertTrue(any("lnv_build_info" in e and "deleted" in e for e in errs), errs)

    def test_violation_2_changed_stable_signature(self):
        schema = make_api_schema()
        base = check_abi.derive_from_api_schema(schema)
        broken = copy.deepcopy(schema)
        broken["x-modules"]["core"]["functions"][0]["signature"] = (
            "LNV_API const char *lnv_result_name(int result);"
        )
        errs = check_abi.check_abi(base, check_abi.derive_from_api_schema(broken))
        self.assertTrue(any("lnv_result_name" in e and "signature changed" in e for e in errs), errs)

    def test_signature_normalization_warns_on_param_rename_and_catches_type_changes(self):
        # Parameter rename, whitespace differences, unnamed params, and LNV_DEPRECATED are ABI-compatible.
        self.assertEqual(
            check_abi.normalize_c_signature("LNV_API const char *lnv_foo(const char *path, size_t len);"),
            check_abi.normalize_c_signature("LNV_API const char* lnv_foo(const char* uri, size_t count);"),
        )
        self.assertEqual(
            check_abi.normalize_c_signature("LNV_API void lnv_bar(LnvNode node, unsigned long count);"),
            check_abi.normalize_c_signature("LNV_DEPRECATED(\"use v2\") LNV_API void lnv_bar(LnvNode, unsigned long);"),
        )
        self.assertEqual(
            check_abi.normalize_c_signature("LNV_API void lnv_cb(void (*fn)(int a, const char *s), const float m[16]);"),
            check_abi.normalize_c_signature("LNV_API void lnv_cb(void (*callback)(int x, const char *name), const float mat[16]);"),
        )
        # Type changes, const removal, pointer-depth changes, array-size changes, and fn-ptr type changes must differ.
        self.assertNotEqual(
            check_abi.normalize_c_signature("LNV_API void lnv_f(const char *p);"),
            check_abi.normalize_c_signature("LNV_API void lnv_f(char *p);"),
        )
        self.assertNotEqual(
            check_abi.normalize_c_signature("LNV_API void lnv_f(uint32_t x);"),
            check_abi.normalize_c_signature("LNV_API void lnv_f(uint64_t x);"),
        )
        self.assertNotEqual(
            check_abi.normalize_c_signature("LNV_API void lnv_f(void *p);"),
            check_abi.normalize_c_signature("LNV_API void lnv_f(void **p);"),
        )
        self.assertNotEqual(
            check_abi.normalize_c_signature("LNV_API void lnv_f(const float m[16]);"),
            check_abi.normalize_c_signature("LNV_API void lnv_f(const float m[9]);"),
        )
        self.assertNotEqual(
            check_abi.normalize_c_signature("LNV_API void lnv_cb(void (*fn)(int a));"),
            check_abi.normalize_c_signature("LNV_API void lnv_cb(void (*fn)(double a));"),
        )

        # check_abi_detailed: rename-only produces 0 errors + 1 warning.
        schema = make_api_schema()
        base = check_abi.derive_from_api_schema(schema)
        renamed = copy.deepcopy(schema)
        renamed["x-modules"]["core"]["functions"][0]["signature"] = (
            "LNV_API const char* lnv_result_name(LnvResult code);"
        )
        errs, warns = check_abi.check_abi_detailed(base, check_abi.derive_from_api_schema(renamed))
        self.assertEqual(errs, [])
        self.assertEqual(len(warns), 1)
        self.assertIn("lnv_result_name", warns[0])

    def test_violation_3_changed_stable_constant_value(self):
        schema = make_api_schema()
        base = check_abi.derive_from_api_schema(schema)
        broken = copy.deepcopy(schema)
        broken["x-modules"]["core"]["constants"][1]["value"] = "-99"
        errs = check_abi.check_abi(base, check_abi.derive_from_api_schema(broken))
        self.assertTrue(any("LNV_ERR_IO" in e and "value changed" in e for e in errs), errs)

    def test_violation_4_stable_references_experimental_type(self):
        schema = make_api_schema()
        base = check_abi.derive_from_api_schema(schema)
        broken = copy.deepcopy(schema)
        broken["x-modules"]["core"]["functions"].append({
            "name": "lnv_bad_bridge",
            "header": "lunivect/core/base.h",
            "signature": "LNV_API void lnv_bad_bridge(LnvMediaSource *src);",
            "stability": "stable",
        })
        errs = check_abi.check_abi(base, check_abi.derive_from_api_schema(broken))
        self.assertTrue(any("lnv_bad_bridge" in e and "LnvMediaSource" in e for e in errs), errs)

    def test_cli_export_check_and_additive_update(self):
        with tempfile.TemporaryDirectory(prefix="lnv_abi_test_") as td:
            root = pathlib.Path(td)
            (root / "schemas").mkdir(parents=True)
            schema = make_api_schema()
            (root / "schemas" / "api.schema.json").write_text(json.dumps(schema), encoding="utf-8")

            self.assertEqual(check_abi.main(["--root", str(root), "--export-baseline"]), 0)
            self.assertEqual(check_abi.main(["--root", str(root), "--check"]), 0)

            # Additive update succeeds
            schema["x-modules"]["core"]["functions"].append({
                "name": "lnv_added_fn",
                "header": "lunivect/core/base.h",
                "signature": "LNV_API void lnv_added_fn(void);",
                "stability": "stable",
            })
            (root / "schemas" / "api.schema.json").write_text(json.dumps(schema), encoding="utf-8")
            self.assertEqual(check_abi.main(["--root", str(root), "--update-additive"]), 0)

            # Non-additive deletion fails --update-additive
            schema["x-modules"]["core"]["functions"].pop(0)
            (root / "schemas" / "api.schema.json").write_text(json.dumps(schema), encoding="utf-8")
            self.assertEqual(check_abi.main(["--root", str(root), "--update-additive"]), 1)

    def test_missing_baseline_fails_closed_by_default(self):
        # 15-tools.md #7: missing specs/abi-1.0.json must fail closed unless allow_missing_baseline=True.
        with tempfile.TemporaryDirectory(prefix="lnv_abi_missing_") as td:
            root = pathlib.Path(td)
            (root / "schemas").mkdir(parents=True)
            schema = make_api_schema()
            (root / "schemas" / "api.schema.json").write_text(json.dumps(schema), encoding="utf-8")

            errs = check_abi.check_repo_abi(root)
            self.assertTrue(any("specs/abi-1.0.json" in e and "missing" in e for e in errs), errs)

            # Even when missing baseline is explicitly opted out (minimal unit test trees),
            # Rule 4 (stable referencing experimental type) must still be enforced.
            self.assertEqual(check_abi.check_repo_abi(root, allow_missing_baseline=True), [])
            schema["x-modules"]["core"]["functions"].append({
                "name": "lnv_bad_bridge",
                "header": "lunivect/core/base.h",
                "signature": "LNV_API void lnv_bad_bridge(LnvMediaSource *src);",
                "stability": "stable",
            })
            (root / "schemas" / "api.schema.json").write_text(json.dumps(schema), encoding="utf-8")
            errs_r4 = check_abi.check_repo_abi(root, allow_missing_baseline=True)
            self.assertTrue(any("LnvMediaSource" in e for e in errs_r4), errs_r4)

    def test_violation_5_stable_struct_unannotated_experimental_member(self):
        with tempfile.TemporaryDirectory(prefix="lnv_abi_struct_exp_") as td:
            root = pathlib.Path(td)
            inc = root / "include" / "lunivect"
            inc.mkdir(parents=True)
            (inc / "sample.h").write_text(
                "/* @stability stable */\n"
                "/** @stability experimental */\n"
                "typedef struct LnvExpPayload { int x; } LnvExpPayload;\n"
                "typedef struct LnvStableWrap {\n"
                "    LnvExpPayload bad;\n"
                "} LnvStableWrap;\n",
                encoding="utf-8",
            )
            errs = check_abi.check_struct_experimental_members(root, ["LnvExpPayload"])
            self.assertTrue(any("LnvStableWrap" in e and "LnvExpPayload" in e for e in errs), errs)

            (inc / "sample.h").write_text(
                "/* @stability stable */\n"
                "/** @stability experimental */\n"
                "typedef struct LnvExpPayload { int x; } LnvExpPayload;\n"
                "typedef struct LnvStableWrap {\n"
                "    LnvExpPayload ok; /* @stability experimental */\n"
                "} LnvStableWrap;\n",
                encoding="utf-8",
            )
            self.assertEqual(check_abi.check_struct_experimental_members(root, ["LnvExpPayload"]), [])

    def test_violation_5_multiline_doc_comment_and_non_typedef_struct(self):
        with tempfile.TemporaryDirectory(prefix="lnv_abi_struct_ml_") as td:
            root = pathlib.Path(td)
            inc = root / "include" / "lunivect"
            inc.mkdir(parents=True)
            # Multiline /** ... @stability experimental */ must be accepted.
            (inc / "ml_ok.h").write_text(
                "/* @stability stable */\n"
                "/** @stability experimental */\n"
                "typedef struct LnvExpPayload { int x; } LnvExpPayload;\n"
                "typedef struct LnvStableWrap {\n"
                "    /** Experimental field.\n"
                "     * @stability experimental\n"
                "     */\n"
                "    LnvExpPayload ok;\n"
                "} LnvStableWrap;\n",
                encoding="utf-8",
            )
            self.assertEqual(check_abi.check_struct_experimental_members(root, ["LnvExpPayload"]), [])

            # Non-typedef `struct X { ... };` must be caught.
            (inc / "ml_ok.h").write_text(
                "/* @stability stable */\n"
                "/** @stability experimental */\n"
                "typedef struct LnvExpPayload { int x; } LnvExpPayload;\n"
                "struct LnvStableNonTypedef {\n"
                "    LnvExpPayload bad;\n"
                "};\n",
                encoding="utf-8",
            )
            errs = check_abi.check_struct_experimental_members(root, ["LnvExpPayload"])
            self.assertTrue(any("LnvStableNonTypedef" in e and "LnvExpPayload" in e for e in errs), errs)

    def test_violation_6_experimental_widget_constants_rejected(self):
        with tempfile.TemporaryDirectory(prefix="lnv_abi_exp_const_") as td:
            root = pathlib.Path(td)
            wdir = root / "metadata" / "widgets"
            wdir.mkdir(parents=True)
            (root / "schemas").mkdir(parents=True)
            (root / "specs").mkdir(parents=True)
            (wdir / "Button.json").write_text(json.dumps({
                "name": "Button",
                "stability": "stable",
                "semantics": {"role": "button"},
                "properties": [{"name": "sharedProp", "values": ["a"]}],
                "events": [{"name": "onClick"}],
            }), encoding="utf-8")
            (wdir / "TableView.json").write_text(json.dumps({
                "name": "TableView",
                "stability": "experimental",
                "semantics": {"role": "table"},
                "properties": [
                    {"name": "sharedProp", "values": ["a"]},
                    {"name": "expProp", "values": ["fast"]},
                ],
                "events": [{"name": "onClick"}, {"name": "onSortRequest"}],
            }), encoding="utf-8")

            bad = [
                "LNV_WIDGET_TABLE_VIEW",
                "LNV_PROP_EXP_PROP",
                "LNV_PROP_EXP_PROP_FAST",
                "LNV_UI_EVENT_SORT_REQUEST",
                "LNV_ROLE_TABLE",
                "LNV_ROLE_TABLE_ROW",
            ]
            shared = ["LNV_WIDGET_BUTTON", "LNV_PROP_SHARED_PROP", "LNV_UI_EVENT_CLICK", "LNV_ROLE_BUTTON"]
            self.assertEqual(check_abi.find_experimental_only_widget_constants(root, bad + shared), sorted(bad))

            # --check and check_repo_abi must reject experimental-only widget constants in baseline.
            schema = make_api_schema()
            for cname in bad + shared:
                schema["x-modules"]["core"]["constants"].append({
                    "name": cname, "header": "lunivect/ui.h", "value": "1u", "stability": "stable",
                })
            (root / "schemas" / "api.schema.json").write_text(json.dumps(schema), encoding="utf-8")
            baseline = check_abi.derive_from_api_schema(schema)
            (root / "specs" / "abi-1.0.json").write_text(json.dumps(baseline), encoding="utf-8")
            errs = check_abi.check_repo_abi(root)
            for cname in bad:
                self.assertTrue(any(cname in e for e in errs), (cname, errs))
            self.assertEqual(check_abi.main(["--root", str(root), "--check"]), 1)

            # Removing experimental-only constants restores --check to passing, while --update-additive blocks re-adding them.
            for cname in bad:
                baseline["stable_constants"].pop(cname)
            (root / "specs" / "abi-1.0.json").write_text(json.dumps(baseline), encoding="utf-8")
            self.assertEqual(check_abi.main(["--root", str(root), "--check"]), 0)
            self.assertEqual(check_abi.main(["--root", str(root), "--update-additive"]), 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
