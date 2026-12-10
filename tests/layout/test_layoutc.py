#!/usr/bin/env python3
"""End-to-end CLI tests for layoutc (check / build / fmt / --version; T3-LAY-02, RFC-0015 §7).
SPDX-License-Identifier: MIT
"""
import json
import pathlib
import subprocess
import sys
import tempfile


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=60)


def main():
    if len(sys.argv) < 2:
        print("usage: test_layoutc.py <path-to-layoutc>", file=sys.stderr)
        return 2
    layoutc = sys.argv[1]

    # 1. --version
    r = run([layoutc, "--version"])
    assert r.returncode == 0, f"--version failed: {r.stderr}"
    assert "metadata_hash=0x" in r.stdout, f"unexpected --version output: {r.stdout}"

    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)

        # Create a res-root with a reusable Component library
        (root / "ui").mkdir()
        (root / "assets").mkdir()
        (root / "assets" / "logo.png").write_bytes(b"\x89PNG\r\n\x1a\n")
        (root / "ui" / "lib.lnvl").write_text(
            "--! lnvl 1\n"
            "{ Library;\n"
            "  { Component; name = \"TrackRow\"; params = { title = \"String\", idx = { type = \"Int32\", default = 0 } };\n"
            "    { Row; { Text; text = bind \"fmt('{0}: {1}', param.idx, param.title)\"; }; };\n"
            "  };\n"
            "  { Theme; name = \"PlayerDark\"; base = \"dark\"; tokens = { [\"brand.accent\"] = \"#ff6600\" }; };\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        main_lnvl = root / "ui" / "main.lnvl"
        main_lnvl.write_text(
            "--! lnvl 1\n"
            "{ Window; title = \"Demo\"; uses = { \"res://ui/lib.lnvl\" };\n"
            "  { Column; padding = 12;\n"
            "    { Image; source = res \"res://assets/logo.png\"; accessibleName = \"Logo\"; };\n"
            "    { TrackRow; title = \"Song A\"; idx = 1; };\n"
            "    { Button; id = \"playBtn\"; text = bind \"player.title\";\n"
            "      background = theme \"brand.accent\"; onClick = \"handlePlay\"; };\n"
            "  };\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        handlers_json = root / "handlers.json"
        handlers_json.write_text('["handlePlay", "handleStop"]\n', encoding="utf-8")
        model_json = root / "model.json"
        model_json.write_text('{"player.title": "String", "tracks.count": "Int32"}\n', encoding="utf-8")

        # 2. check --format json on clean file
        r = run([
            layoutc, "check", str(main_lnvl),
            "--res-root", str(root),
            "--handlers", str(handlers_json),
            "--model-schema", str(model_json),
            "--format", "json",
        ])
        assert r.returncode == 0, f"clean check failed ({r.returncode}): {r.stdout} {r.stderr}"
        obj = json.loads(r.stdout)
        assert obj["schema_version"] == 1
        assert obj["metadata_hash"].startswith("0x") and len(obj["metadata_hash"]) == 18
        assert obj["ok"] is True
        assert obj["diagnostics"] == []

        # 3. check --format json on file with typo property -> LNVL3002 + hint + structured fix
        bad_lnvl = root / "ui" / "bad.lnvl"
        bad_lnvl.write_text(
            "--! lnvl 1\n"
            "{ Button; widht = 100; onClick = \"unregisteredFn\"; text = bind \"unknown.path\"; }\n",
            encoding="utf-8",
            newline="\n",
        )
        r = run([
            layoutc, "check", str(bad_lnvl),
            "--handlers", str(handlers_json),
            "--model-schema", str(model_json),
            "--format", "json",
        ])
        assert r.returncode == 1, f"expected exit 1 on bad.lnvl, got {r.returncode}"
        obj = json.loads(r.stdout)
        assert obj["ok"] is False
        codes = {d["code"]: d for d in obj["diagnostics"]}
        assert "LNVL3002" in codes, f"missing LNVL3002 in {codes}"
        assert "fix" in codes["LNVL3002"] and codes["LNVL3002"]["fix"]["replacement"] == "width"
        assert codes["LNVL3002"]["span"]["start_line"] == 2
        assert "LNVL3008" in codes, f"missing LNVL3008 (unregistered handler) in {codes}"
        assert "LNVL4005" in codes, f"missing LNVL4005 (model schema mismatch) in {codes}"

        # 4. --warnings-as-errors & --no-lint
        warn_lnvl = root / "ui" / "warn.lnvl"
        warn_lnvl.write_text(
            "--! lnvl 1\n"
            "{ Column; { Button; }; }\n",
            encoding="utf-8",
            newline="\n",
        )
        r_warn = run([layoutc, "check", str(warn_lnvl), "--warnings-as-errors", "--format", "json"])
        assert r_warn.returncode == 1
        assert any(d["code"] == "LNVL6002" for d in json.loads(r_warn.stdout)["diagnostics"])
        r_nolint = run([layoutc, "check", str(warn_lnvl), "--warnings-as-errors", "--no-lint", "--format", "json"])
        assert r_nolint.returncode == 0

        # 5. build + --strip-debug
        out_full = root / "main.lnvlb"
        out_strip = root / "main_strip.lnvlb"
        r1 = run([layoutc, "build", str(main_lnvl), "-o", str(out_full), "--res-root", str(root)])
        assert r1.returncode == 0, f"build failed: {r1.stderr}"
        r2 = run([layoutc, "build", str(main_lnvl), "-o", str(out_strip), "--res-root", str(root), "--strip-debug"])
        assert r2.returncode == 0, f"build --strip-debug failed: {r2.stderr}"
        b1 = out_full.read_bytes()
        b2 = out_strip.read_bytes()
        assert b1[:4] == b"LNVL" and b2[:4] == b"LNVL"
        assert b"DBUG" in b1 and b"DBUG" not in b2
        assert len(b2) < len(b1)

        # 6. fmt --check & --write
        ugly = root / "ui" / "ugly.lnvl"
        ugly.write_text("--! lnvl 1\n{Row;width=100,height=40;{Text;text=\"hi\"}}", encoding="utf-8", newline="\n")
        r_chk1 = run([layoutc, "fmt", "--check", str(ugly)])
        assert r_chk1.returncode == 1
        r_wr = run([layoutc, "fmt", "--write", str(ugly)])
        assert r_wr.returncode == 0
        r_chk2 = run([layoutc, "fmt", "--check", str(ugly)])
        assert r_chk2.returncode == 0

    print("PASS: all layoutc CLI tests (check, build, --strip-debug, fmt, --version, JSON diagnostics)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
