#!/usr/bin/env python3
"""End-to-end CLI tests for layoutc (check / build / fmt / --version; T3-LAY-02, RFC-0015 §7).
SPDX-License-Identifier: MIT
"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=60)


def test_widgets(layoutc):
    """--widgets: the widgets of an application, for `check` and `build` (RFC-0043 section 9.4)."""
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)

        def put(name, text):
            path = root / name
            path.write_text(text, encoding="utf-8", newline="\n")
            return str(path)

        lib = put("lib.json", json.dumps({"format": 1, "widgets": [
            {"name": "Graph", "content": "multiple", "focusable": True,
             "properties": [{"name": "zoomLevel", "type": "Float", "min": 0.1, "max": 8, "bindable": True},
                            {"name": "slot", "type": "Int32", "attached": True}],
             "events": [{"name": "onConnect", "routing": "bubble"}]}]}))
        app = put("app.json", json.dumps({"format": 1, "widgets": [
            {"name": "NodeGraph", "base": "Graph", "content": "multiple"}]}))
        ui = put("main.lnvl", "--! lnvl 1\n{ NodeGraph; zoomLevel = 0.1; onConnect = \"c\"; { Text; text = \"a\"; [\"Graph.slot\"] = 2; }; }\n")
        out = root / "main.lnvlb"

        r = run([layoutc, "check", ui, "--format", "json"])
        assert r.returncode == 1, r.stdout
        plain = json.loads(r.stdout)
        first = plain["diagnostics"][0]
        assert first["code"] == "LNVL3001" and "--widgets to layoutc" in first["hint"], first
        assert not any(d["code"] == "LNVL3008" for d in plain["diagnostics"]), plain

        r = run([layoutc, "check", ui, "--widgets", lib, "--widgets", app, "--format", "json"])
        assert r.returncode == 0, r.stdout + r.stderr
        with_both = json.loads(r.stdout)
        assert with_both["diagnostics"] == [] and with_both["metadata_hash"] != plain["metadata_hash"], with_both
        # The option can stand anywhere.
        r = run([layoutc, "build", "--widgets", lib, ui, "-o", str(out), "--widgets", app])
        assert r.returncode == 0, r.stderr
        assert "0x%016x" % int.from_bytes(out.read_bytes()[16:24], "little") == with_both["metadata_hash"]

        # What is wrong, and in which file. Nothing is written.
        out.unlink()
        bad = put("bad.json", '{ "format": 1,\n  "widgets": [ { "name": "Bad", "content": "none", "propertys": [] } ] }\n')
        for files, text in (
            ([app, lib], f"{app}:1: there is no base class 'Graph' of 'NodeGraph'"),
            ([lib, lib], f"{lib}:1: a file that was given before has a widget 'Graph'"),
            ([lib, bad], f"{bad}:2: a widget has no 'propertys'"),
            ([lib, app, bad], f"{bad}:2: a widget has no 'propertys'"),
            ([str(root / "none.json")], f"{root / 'none.json'}: cannot open the file"),
            ([put("newer.json", '{ "format": 2 }')], "'format' is 2: a later version of Lunivect"),
            ([put("text.json", "widgets")], f"{root / 'text.json'}:1:1: "),
        ):
            for command in (["check", ui], ["build", ui, "-o", str(out)]):
                r = run([layoutc] + command + [a for f in files for a in ("--widgets", f)])
                assert r.returncode == 2 and r.stderr.startswith("layoutc: --widgets: ") and text in r.stderr, (files, r.stderr)
                assert not out.exists()
        # An error is one line, whatever is in the file, and nothing of it gets to the terminal as a command.
        odd = put("odd.json", '{ "name": "A", "content": "none", "base": "x\\n\\u001b[31my" }')
        r = run([layoutc, "check", ui, "--widgets", odd])
        assert r.returncode == 2 and r.stderr.count("\n") == 1 and "\x1b" not in r.stderr and "'x??[31my'" in r.stderr, repr(r.stderr)
        odd = put("odd.json", '{ "name": "A", "content": "none", "properties": [ { "name": "p", "type": "Enum", "values": [ "x\\n\\u001by" ] }, '
                              '{ "name": "q", "type": "Enum", "values": [ "z\\u009b" ] } ] }')
        odd_ui = put("odd.lnvl", '--! lnvl 1\n{ A; p = "xy"; q = "z"; ["a\\n\\27\u009b.b"] = 1; }\n')
        r = run([layoutc, "check", odd_ui, "--widgets", odd])
        assert r.returncode == 1 and r.stderr.count("\n") == 5 and "\x1b" not in r.stderr, repr(r.stderr)
        assert "did you mean 'x??y'?" in r.stderr and "did you mean 'z?'?" in r.stderr and "'a???.b'" in r.stderr, repr(r.stderr)
        r = run([layoutc, "check", odd_ui, "--widgets", odd, "--format", "json"])
        assert r.returncode == 1 and any("'x\n\x1by'" in d.get("hint", "") for d in json.loads(r.stdout)["diagnostics"]), r.stdout
        if os.name == "posix":   # other systems have no such names; bytes above 127 are a letter in some encoding
            odd_path = os.fsencode(td) + b"/a\n\xc2\x9b.lnvl"
            with open(odd_path, "wb") as f:
                f.write(b"--! lnvl 1\n{ NoSuch; }\n")
            err = subprocess.run([layoutc, "check", odd_path], capture_output=True, timeout=60).stderr
            assert b"/a?\xc2\x9b.lnvl:2:" in err, err
        # A folder is no file, on Linux it can be opened all the same; and 8 MiB is all that is read.
        r = run([layoutc, "check", ui, "--widgets", str(root)])
        assert r.returncode == 2 and ("cannot open the file" in r.stderr or "cannot read the file" in r.stderr), r.stderr
        with open(lib, encoding="utf-8") as f:
            text = f.read()
        big = put("big.json", text + " " * ((8 << 20) - len(text)))
        assert run([layoutc, "check", ui, "--widgets", big, "--widgets", app]).returncode == 0
        big = put("big.json", text + " " * ((8 << 20) + 1 - len(text)))
        r = run([layoutc, "check", ui, "--widgets", big, "--widgets", app])
        assert r.returncode == 2 and f"{big}: larger than 8 MiB" in r.stderr, r.stderr
        for option in ("--handlers", "--model-schema"):
            r = run([layoutc, "check", ui, "--widgets", lib, "--widgets", app, option, str(root / "none.json")])
            assert r.returncode == 2 and f"failed to load {option} JSON" in r.stderr, r.stderr
        r = run([layoutc, "check", ui, "--widgets"])
        assert r.returncode == 2 and "--widgets: " not in r.stderr, r.stderr   # the option is wrong, not a file
        r = run([layoutc, "check", ui] + ["--widgets", lib] * 65)
        assert r.returncode == 2 and "more than 64 times --widgets" in r.stderr, r.stderr

        # A file of the metagen form, one widget each: all of metadata/widgets, under other names.
        metadata = pathlib.Path(__file__).resolve().parents[2] / "metadata" / "widgets"
        if metadata.is_dir():
            files, names = [], []
            for path in sorted(metadata.glob("*.json")):
                widget = json.loads(path.read_text(encoding="utf-8"))
                if widget["name"] == "Node":
                    continue
                widget["name"] = "My" + widget["name"]
                files.append(put(path.name, json.dumps(widget)))
                if not widget.get("abstract"):
                    names.append(widget["name"])
            assert len(files) > 40
            every = put("every.lnvl", "--! lnvl 1\n{ Column; " + " ".join(f"{{ {n}; width = 1; }};" for n in names) + " }\n")
            r = run([layoutc, "check", every, "--no-lint"] + [a for f in files for a in ("--widgets", f)])
            assert r.returncode == 0, r.stderr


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

    test_widgets(layoutc)
    print("PASS: all layoutc CLI tests (check, build, --strip-debug, fmt, --version, JSON diagnostics)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
