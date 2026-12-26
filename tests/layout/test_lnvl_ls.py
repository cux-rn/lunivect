#!/usr/bin/env python3
"""End-to-end stdio JSON-RPC 2.0 tests for lnvl-ls (T4-LSP-01, ADR-0017 §2.3).
SPDX-License-Identifier: MIT
"""
import io
import json
import pathlib
import subprocess
import sys
import tempfile


def encode_msg(obj):
    body = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    header = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
    return header + body


def read_msg(stream):
    headers = {}
    while True:
        line = stream.readline()
        if not line:
            raise EOFError("unexpected EOF reading LSP header")
        if line in (b"\r\n", b"\n"):
            break
        text = line.decode("ascii").strip()
        k, v = text.split(":", 1)
        headers[k.strip().lower()] = v.strip()
    cl = int(headers["content-length"])
    body = stream.read(cl)
    if len(body) != cl:
        raise EOFError(f"truncated LSP body: expected {cl}, got {len(body)}")
    return json.loads(body.decode("utf-8"))


def run_utf16_session(exe):
    proc = subprocess.Popen(
        [exe, "--stdio"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    try:
        # 1. initialize without positionEncodings -> must negotiate utf-16; test >2^53 int64 ID
        big_id = 9007199254740993
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": big_id,
            "method": "initialize",
            "params": {"processId": None, "rootUri": None, "capabilities": {}},
        }))
        proc.stdin.flush()
        resp = read_msg(proc.stdout)
        assert resp["id"] == big_id, f"int64 id precision lost: {resp}"
        caps = resp["result"]["capabilities"]
        assert caps["positionEncoding"] == "utf-16", caps
        assert caps["textDocumentSync"]["change"] == 2, caps
        assert caps["documentFormattingProvider"] is True, caps

        # 2. initialized notification
        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "method": "initialized", "params": {}}))

        # 3. didOpen with 4-byte emoji before typo property `fontSiz`
        #    `--! lnvl 1\n{ Text; text = "😀"; fontSiz = 14; }`
        #    Line 1 UTF-8 bytes: `{ Text; text = "` (16) + `😀` (4) + `"; ` (3) -> byte col 23
        #    Line 1 UTF-16 units: 16 + 2 + 3 -> utf-16 col 21
        src = '--! lnvl 1\n{ Text; text = "\U0001F600"; fontSiz = 14; }'
        uri = "file:///demo/main.lnvl"
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didOpen",
            "params": {"textDocument": {"uri": uri, "languageId": "lnvl", "version": 1, "text": src}},
        }))
        proc.stdin.flush()
        notif = read_msg(proc.stdout)
        assert notif["method"] == "textDocument/publishDiagnostics", notif
        diags = notif["params"]["diagnostics"]
        assert len(diags) >= 1, notif
        d0 = diags[0]
        assert d0["range"]["start"] == {"line": 1, "character": 21}, f"expected utf-16 col 21, got {d0}"
        assert d0["range"]["end"] == {"line": 1, "character": 33}, d0

        # 4. codeAction -> Quick Fix for `fontSiz` -> `fontSize`
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 2,
            "method": "textDocument/codeAction",
            "params": {
                "textDocument": {"uri": uri},
                "range": d0["range"],
                "context": {"diagnostics": diags},
            },
        }))
        proc.stdin.flush()
        ca_resp = read_msg(proc.stdout)
        assert ca_resp["id"] == 2
        actions = ca_resp["result"]
        assert len(actions) >= 1 and actions[0]["kind"] == "quickfix", actions
        edit = actions[0]["edit"]["changes"][uri][0]
        assert edit["newText"] == "fontSize", edit
        # Quick Fix replaces just the key identifier `fontSiz` (cols 21..28 in UTF-16)
        assert edit["range"] == {"start": {"line": 1, "character": 21}, "end": {"line": 1, "character": 28}}, edit

        # 5. incremental didChange applying the Quick Fix -> 0 diagnostics
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didChange",
            "params": {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [{"range": edit["range"], "text": edit["newText"]}],
            },
        }))
        proc.stdin.flush()
        notif2 = read_msg(proc.stdout)
        assert notif2["method"] == "textDocument/publishDiagnostics"
        assert notif2["params"]["diagnostics"] == [], notif2

        # 6. formatting preserves comment and produces clean multi-line edit
        commented = '--! lnvl 1\n-- header comment\n{ Text; text = "hi"; fontSize = 14; }\n'
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didChange",
            "params": {
                "textDocument": {"uri": uri, "version": 3},
                "contentChanges": [{"text": commented}],
            },
        }))
        proc.stdin.flush()
        notif3 = read_msg(proc.stdout)
        assert notif3["params"]["diagnostics"] == [], notif3

        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": "fmt-req",
            "method": "textDocument/formatting",
            "params": {"textDocument": {"uri": uri}, "options": {"tabSize": 4, "insertSpaces": True}},
        }))
        proc.stdin.flush()
        fmt_resp = read_msg(proc.stdout)
        assert fmt_resp["id"] == "fmt-req"
        edits = fmt_resp["result"]
        assert len(edits) == 1, edits
        assert "-- header comment" in edits[0]["newText"], edits
        assert "    fontSize = 14;" in edits[0]["newText"], edits

        # 7. IDE features end-to-end (completion, hover, definition, rename, semanticTokens, documentColor)
        ide_doc = (
            '--! lnvl 1\n'
            '{ Library;\n'
            '    { Component; name = "Tag"; { Text; text = "x"; foreground = "#3366FF"; }; };\n'
            '    { Component; name = "Card"; { Column; { Tag; }; { Button; onClick = "go"; }; }; };\n'
            '}\n'
        )
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didChange",
            "params": {
                "textDocument": {"uri": uri, "version": 4},
                "contentChanges": [{"text": ide_doc}],
            },
        }))
        proc.stdin.flush()
        notif4 = read_msg(proc.stdout)
        assert notif4["params"]["diagnostics"] == [], notif4

        # 7a. completion on `{ Tag; }` -> includes Tag and Button
        #     line 3: `    { Component; name = "Card"; { Column; { Tag; }; { Button; onClick = "go"; }; }; };`
        #             `Tag` starts at col 44, `Button` starts at col 54
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 70,
            "method": "textDocument/completion",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 45}},
        }))
        proc.stdin.flush()
        comp_resp = read_msg(proc.stdout)
        labels = {item["label"] for item in comp_resp["result"]}
        assert "Tag" in labels, labels

        # 7b. hover on Button
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 71,
            "method": "textDocument/hover",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 56}},
        }))
        proc.stdin.flush()
        hov_resp = read_msg(proc.stdout)
        assert "widget Button" in hov_resp["result"]["contents"]["value"], hov_resp

        # 7c. definition on `{ Tag; }` -> line 2 (`name = "Tag"`)
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 72,
            "method": "textDocument/definition",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 45}},
        }))
        proc.stdin.flush()
        def_resp = read_msg(proc.stdout)
        assert def_resp["result"]["range"]["start"]["line"] == 2, def_resp

        # 7d. rename `Tag` -> `Chip` updates both declaration and usage (2 edits)
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 73,
            "method": "textDocument/rename",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 45}, "newName": "Chip"},
        }))
        proc.stdin.flush()
        ren_resp = read_msg(proc.stdout)
        ren_edits = ren_resp["result"]["changes"][uri]
        assert len(ren_edits) == 2 and all(e["newText"] == "Chip" for e in ren_edits), ren_resp

        # 7e. semanticTokens/full
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 74,
            "method": "textDocument/semanticTokens/full",
            "params": {"textDocument": {"uri": uri}},
        }))
        proc.stdin.flush()
        sem_resp = read_msg(proc.stdout)
        sdata = sem_resp["result"]["data"]
        assert len(sdata) >= 25 and len(sdata) % 5 == 0, sem_resp

        # 7f. documentColor + colorPresentation
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 75,
            "method": "textDocument/documentColor",
            "params": {"textDocument": {"uri": uri}},
        }))
        proc.stdin.flush()
        col_resp = read_msg(proc.stdout)
        assert len(col_resp["result"]) == 1, col_resp
        c0 = col_resp["result"][0]
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 76,
            "method": "textDocument/colorPresentation",
            "params": {"textDocument": {"uri": uri}, "color": c0["color"], "range": c0["range"]},
        }))
        proc.stdin.flush()
        cp_resp = read_msg(proc.stdout)
        assert cp_resp["result"][0]["label"] == "#3366FF", cp_resp

        # 8. Unknown method -> JSON-RPC -32601
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 77,
            "method": "textDocument/nonExistentMethod",
            "params": {},
        }))
        proc.stdin.flush()
        err_resp = read_msg(proc.stdout)
        assert err_resp["id"] == 77 and err_resp["error"]["code"] == -32601, err_resp

        # 8. didClose clears diagnostics
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didClose",
            "params": {"textDocument": {"uri": uri}},
        }))
        proc.stdin.flush()
        close_notif = read_msg(proc.stdout)
        assert close_notif["method"] == "textDocument/publishDiagnostics"
        assert close_notif["params"]["diagnostics"] == []

        # 9. shutdown + exit -> exit code 0
        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "id": 99, "method": "shutdown"}))
        proc.stdin.flush()
        shut_resp = read_msg(proc.stdout)
        assert shut_resp["id"] == 99 and shut_resp["result"] is None, shut_resp

        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "method": "exit"}))
        proc.stdin.flush()
        rc = proc.wait(timeout=15)
        assert rc == 0, f"expected exit code 0 after shutdown+exit, got {rc}"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)


def run_utf8_session(exe):
    proc = subprocess.Popen(
        [exe],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    try:
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {
                "capabilities": {
                    "general": {"positionEncodings": ["utf-8", "utf-16"]},
                }
            },
        }))
        proc.stdin.flush()
        resp = read_msg(proc.stdout)
        assert resp["result"]["capabilities"]["positionEncoding"] == "utf-8", resp

        src = '--! lnvl 1\n{ Text; text = "\U0001F600"; fontSiz = 14; }'
        uri = "file:///demo/utf8.lnvl"
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didOpen",
            "params": {"textDocument": {"uri": uri, "languageId": "lnvl", "version": 1, "text": src}},
        }))
        proc.stdin.flush()
        notif = read_msg(proc.stdout)
        d0 = notif["params"]["diagnostics"][0]
        # UTF-8 byte offset: 16 + 4 + 3 = 23 (vs 21 in UTF-16); field `fontSiz = 14` spans 12 bytes
        assert d0["range"]["start"] == {"line": 1, "character": 23}, f"expected utf-8 col 23, got {d0}"
        assert d0["range"]["end"] == {"line": 1, "character": 35}, d0

        # Exit without prior shutdown must return exit code 1 per LSP 3.17
        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "method": "exit"}))
        proc.stdin.flush()
        rc = proc.wait(timeout=15)
        assert rc == 1, f"expected exit code 1 when exiting without shutdown, got {rc}"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)


def run_widgets_session(exe):
    """--widgets: a right file and a wrong one. The server says what is wrong and goes on (RFC-0043 section 9.4)."""
    with tempfile.TemporaryDirectory() as td:
        good = pathlib.Path(td) / "good.json"
        good.write_text(json.dumps({"format": 1, "widgets": [
            {"name": "HexView", "content": "none", "properties": [{"name": "bytesPerRow", "type": "Int32"}]}]}), encoding="utf-8")
        bad = pathlib.Path(td) / "bad.json"
        bad.write_text('{ "format": 1 }', encoding="utf-8")
        odd = pathlib.Path(td) / "odd.json"
        odd.write_text('{ "name": "A", "content": "none", "base": "x\\n\\u001by" }', encoding="utf-8")
        text = "--! lnvl 1\n{ HexView; bytesPerRow = 4; }\n"
        messages = [
            {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}},
            {"jsonrpc": "2.0", "method": "initialized", "params": {}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen",
             "params": {"textDocument": {"uri": "file:///w.lnvl", "languageId": "lnvl", "version": 1, "text": text}}},
            {"jsonrpc": "2.0", "id": 2, "method": "shutdown"},
            {"jsonrpc": "2.0", "method": "exit"},
        ]
        done = subprocess.run([exe, "--stdio", "--widgets", str(bad), "--widgets", str(good), "--widgets", str(odd)],
                              input=b"".join(encode_msg(m) for m in messages), capture_output=True, timeout=30)
        assert done.returncode == 0, done
        assert b"'widgets' is missing" in done.stderr, done.stderr
        assert b"'x??y'" in done.stderr and done.stderr.count(b"\n") == 2 and b"\x1b" not in done.stderr, done.stderr
        out = io.BytesIO(done.stdout)
        assert read_msg(out)["id"] == 1
        said = read_msg(out)
        assert said["method"] == "window/showMessage" and said["params"]["type"] == 1, said
        first, second = said["params"]["message"].split("\n")   # a line for each file
        assert first == f"--widgets: {bad}:1: 'widgets' is missing" and second.startswith(f"--widgets: {odd}:1: ") and "'x??y'" in second, said
        shown = read_msg(out)
        assert shown["method"] == "textDocument/publishDiagnostics" and shown["params"]["diagnostics"] == [], shown
        assert read_msg(out)["id"] == 2


def main():
    if len(sys.argv) != 2:
        print("usage: test_lnvl_ls.py <path-to-lnvl-ls>", file=sys.stderr)
        return 2
    exe = sys.argv[1]

    v = subprocess.run([exe, "--version"], capture_output=True, text=True, timeout=15)
    assert v.returncode == 0 and "lnvl-ls" in v.stdout, v

    run_utf16_session(exe)
    run_utf8_session(exe)
    run_widgets_session(exe)

    for wrong in (["--widgets"], ["--stdio", "--widgets"], ["--widget", "a.json"]):   # no file, and no such option
        r = subprocess.run([exe] + wrong, input=b"", capture_output=True, timeout=15)
        assert r.returncode == 2 and b"unknown option" in r.stderr, (wrong, r)

    # Abnormal termination (malformed LSP header) must exit non-zero (PR #139 follow-up)
    bad = subprocess.run([exe, "--stdio"], input=b"MalformedHeader\r\n\r\n", capture_output=True, timeout=15)
    assert bad.returncode == 1, f"expected non-zero exit code on malformed header, got {bad.returncode}"

    print("PASS: all lnvl-ls end-to-end stdio JSON-RPC 2.0 tests (utf-16/utf-8 emoji, diagnostics, quickfix, incremental, formatting, completion, hover, definition, rename, semanticTokens, documentColor, exit codes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
