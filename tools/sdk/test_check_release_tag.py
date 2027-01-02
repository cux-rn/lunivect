#!/usr/bin/env python3
"""Unit tests for tools/sdk/check_release_tag.py (TR-DIST-01).
SPDX-License-Identifier: MIT
"""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_release_tag as crt  # noqa: E402

SHA_COMMIT = "1111111111111111111111111111111111111111"
SHA_TAGOBJ = "2222222222222222222222222222222222222222"
SHA_OTHER = "3333333333333333333333333333333333333333"


class CheckReleaseTagTest(unittest.TestCase):
    def test_annotated_tag_matches(self) -> None:
        ls_out = f"{SHA_TAGOBJ}\trefs/tags/v1.0.0\n{SHA_COMMIT}\trefs/tags/v1.0.0^{{}}\n"
        self.assertEqual(crt.validate_release_tag("v1.0.0", SHA_COMMIT, "1.0.0", ls_out), [])

    def test_lightweight_tag_matches(self) -> None:
        ls_out = f"{SHA_COMMIT}\trefs/tags/v1.0.0\n"
        self.assertEqual(crt.validate_release_tag("v1.0.0", SHA_COMMIT, "1.0.0", ls_out), [])

    def test_commit_mismatch_fails(self) -> None:
        ls_out = f"{SHA_TAGOBJ}\trefs/tags/v1.0.0\n{SHA_OTHER}\trefs/tags/v1.0.0^{{}}\n"
        errs = crt.validate_release_tag("v1.0.0", SHA_COMMIT, "1.0.0", ls_out)
        self.assertEqual(len(errs), 1)
        self.assertIn(SHA_OTHER, errs[0])

    def test_version_mismatch_fails(self) -> None:
        ls_out = f"{SHA_COMMIT}\trefs/tags/v1.0.1\n"
        errs = crt.validate_release_tag("v1.0.1", SHA_COMMIT, "1.0.0", ls_out)
        self.assertEqual(len(errs), 1)
        self.assertIn("1.0.1", errs[0])
        self.assertIn("1.0.0", errs[0])

    def test_missing_tag_fails(self) -> None:
        errs = crt.validate_release_tag("v1.0.0", SHA_COMMIT, "1.0.0", "")
        self.assertEqual(len(errs), 1)
        self.assertIn("not found", errs[0])

    def test_bad_tag_format_fails(self) -> None:
        errs = crt.validate_release_tag("1.0.0", SHA_COMMIT, "1.0.0", f"{SHA_COMMIT}\trefs/tags/1.0.0\n")
        self.assertEqual(len(errs), 1)
        self.assertIn("invalid tag", errs[0])


if __name__ == "__main__":
    unittest.main()
