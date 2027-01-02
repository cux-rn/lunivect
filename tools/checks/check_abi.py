#!/usr/bin/env python3
"""Lunivect 1.0 C ABI gate (T4S-ABI-01, ADR-0018 §2.3, RFC-0021 §4).

Derives the 1.0 stable C ABI baseline directly from the metagen-generated
`schemas/api.schema.json` (single source of truth; no second C header parser)
and enforces:
  1. No `@stability stable` exported function is deleted or moved across headers.
  2. No `@stability stable` function signature is altered (normalized by stripping
     parameter names, whitespace, and `LNV_DEPRECATED(...)` annotations; parameter
     rename or formatting-only diffs emit a non-fatal warning rather than failing).
  3. No `@stability stable` constant/enum/flag value is deleted or altered.
  4. Zero `@stability stable` functions reference any `@stability experimental` type.
  5. Purely additive new `stable` functions/constants and any `experimental` changes are allowed.

Usage:
  python tools/checks/check_abi.py --check [--root DIR]
  python tools/checks/check_abi.py --export-baseline [--root DIR]
  python tools/checks/check_abi.py --update-additive [--root DIR]

SPDX-License-Identifier: MIT
"""
import argparse
import json
import pathlib
import re
import sys

SCHEMA_VERSION = 1
BASELINE_VERSION = "1.0.0"

_C_QUALIFIERS = frozenset({"const", "volatile", "restrict"})
_C_TAG_KEYWORDS = frozenset({"struct", "union", "enum"})
_C_TYPE_KEYWORDS = frozenset({
    "void", "char", "short", "int", "long", "float", "double",
    "signed", "unsigned", "bool", "_Bool",
    "const", "volatile", "restrict", "struct", "union", "enum",
})
_TOKEN_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*|\.\.\.|\*")
_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_ARRAY_SUFFIX_RE = re.compile(r"\[\s*([^\]]*)\s*\]$")


def _split_top_level(text, sep=","):
    """Split `text` by `sep` outside nested parentheses and brackets."""
    parts = []
    cur = []
    depth = 0
    for ch in text:
        if ch in "([":
            depth += 1
            cur.append(ch)
        elif ch in ")]":
            depth = max(0, depth - 1)
            cur.append(ch)
        elif ch == sep and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    tail = "".join(cur).strip()
    if tail or parts:
        parts.append(tail)
    return parts


def _find_matching_open_paren(text, close_idx):
    depth = 0
    for i in range(close_idx, -1, -1):
        ch = text[i]
        if ch == ")":
            depth += 1
        elif ch == "(":
            depth -= 1
            if depth == 0:
                return i
    return -1


def _strip_leading_annotations(sig):
    """Strip LNV_API, LNV_NORETURN, LNV_MUST_CHECK, LNV_INLINE, and LNV_DEPRECATED(...) prefixes."""
    s = " ".join(sig.strip().rstrip(";").split())
    while True:
        changed = False
        for kw in ("LNV_API", "LNV_NORETURN", "LNV_MUST_CHECK", "LNV_INLINE", "extern"):
            if s.startswith(kw) and (len(s) == len(kw) or not (s[len(kw)].isalnum() or s[len(kw)] == "_")):
                s = s[len(kw):].lstrip()
                changed = True
        if s.startswith("LNV_DEPRECATED"):
            rest = s[len("LNV_DEPRECATED"):].lstrip()
            if rest.startswith("("):
                depth = 0
                in_str = False
                esc = False
                end = -1
                for i, ch in enumerate(rest):
                    if in_str:
                        if esc:
                            esc = False
                        elif ch == "\\":
                            esc = True
                        elif ch == '"':
                            in_str = False
                    else:
                        if ch == '"':
                            in_str = True
                        elif ch == "(":
                            depth += 1
                        elif ch == ")":
                            depth -= 1
                            if depth == 0:
                                end = i
                                break
                if end >= 0:
                    s = rest[end + 1:].lstrip()
                    changed = True
        if not changed:
            break
    return s


def _format_tokens(tokens):
    out = []
    for tok in tokens:
        if not out:
            out.append(tok)
            continue
        prev = out[-1]
        if tok == "*":
            if prev == "*":
                out.append("*")
            else:
                out.append(" *")
        elif prev == "*":
            out.append(" " + tok)
        else:
            out.append(" " + tok)
    return "".join(out)


def _strip_param_name_from_tokens(tokens):
    if not tokens:
        return tokens
    last = tokens[-1]
    if not _IDENT_RE.match(last) or last in _C_TYPE_KEYWORDS:
        return tokens
    prev = tokens[:-1]
    if not prev:
        return tokens
    if prev[-1] in _C_TAG_KEYWORDS:
        return tokens
    # Only drop `last` when `prev` already contains a base type or pointer (not qualifiers alone).
    has_type_before = any(t == "*" or t not in _C_QUALIFIERS for t in prev)
    if has_type_before:
        return prev
    return tokens


def normalize_c_param(param):
    """Normalize one C parameter declaration to its canonical type string (parameter name removed)."""
    p = " ".join(param.strip().split())
    if not p or p == "void":
        return "void"
    if p == "...":
        return "..."

    # Function pointer parameter, e.g. `void (*cb)(int x, const char *name)`
    if p.endswith(")"):
        args_open = _find_matching_open_paren(p, len(p) - 1)
        if args_open > 0:
            before_args = p[:args_open].rstrip()
            if before_args.endswith(")"):
                ptr_open = _find_matching_open_paren(before_args, len(before_args) - 1)
                if ptr_open >= 0:
                    ptr_inner = before_args[ptr_open + 1:-1]
                    if "*" in ptr_inner:
                        ret_part = _format_tokens(_TOKEN_RE.findall(before_args[:ptr_open]))
                        ptr_tokens = _strip_param_name_from_tokens(_TOKEN_RE.findall(ptr_inner))
                        inner_params = _split_top_level(p[args_open + 1:-1])
                        norm_inner = [normalize_c_param(ip) for ip in inner_params] if inner_params else ["void"]
                        ptr_str = "".join(ptr_tokens) if all(t == "*" for t in ptr_tokens) else _format_tokens(ptr_tokens)
                        return f"{ret_part} ({ptr_str})({', '.join(norm_inner)})".strip()

    # Preserve array bounds such as `const float m[16]` -> `const float[16]`.
    arrays = []
    head = p
    while True:
        m = _ARRAY_SUFFIX_RE.search(head)
        if not m:
            break
        bound = " ".join(m.group(1).split())
        arrays.append(f"[{bound}]")
        head = head[:m.start()].rstrip()
    arrays.reverse()

    tokens = _strip_param_name_from_tokens(_TOKEN_RE.findall(head))
    base = _format_tokens(tokens)
    return base + "".join(arrays)


def normalize_c_signature(sig):
    """Normalize a C function declaration for ABI comparison (strips parameter names & whitespace)."""
    s = _strip_leading_annotations(sig)
    if not s.endswith(")"):
        return _format_tokens(_TOKEN_RE.findall(s))
    open_idx = _find_matching_open_paren(s, len(s) - 1)
    if open_idx < 0:
        return s
    prefix = _format_tokens(_TOKEN_RE.findall(s[:open_idx]))
    raw_params = s[open_idx + 1:-1].strip()
    if not raw_params or raw_params == "void":
        norm_params = ["void"]
    else:
        norm_params = [normalize_c_param(p) for p in _split_top_level(raw_params)]
    return f"{prefix}({', '.join(norm_params)})"


def derive_from_api_schema(api_schema):
    """Extract the stable ABI surface + experimental type set from schemas/api.schema.json."""
    modules = api_schema.get("x-modules")
    if not isinstance(modules, dict):
        raise ValueError("schemas/api.schema.json missing 'x-modules' object")

    stable_functions = {}
    stable_constants = {}
    experimental_types = set()

    for _mod, info in sorted(modules.items()):
        for fn in info.get("functions", []):
            st = fn.get("stability")
            if st == "stable":
                name = fn["name"]
                if name in stable_functions:
                    raise ValueError(f"duplicate stable function in api.schema.json: {name}")
                stable_functions[name] = {
                    "header": fn["header"],
                    "signature": fn["signature"],
                }
        for c in info.get("constants", []):
            if c.get("stability") == "stable":
                cname = c["name"]
                if cname in stable_constants and stable_constants[cname]["value"] != c["value"]:
                    raise ValueError(f"conflicting stable constant '{cname}' in api.schema.json")
                stable_constants[cname] = {
                    "header": c["header"],
                    "value": c["value"],
                }
        for t in info.get("types", []):
            if t.get("stability") == "experimental":
                experimental_types.add(t["name"])

    return {
        "schema_version": SCHEMA_VERSION,
        "baseline_version": BASELINE_VERSION,
        "source": "schemas/api.schema.json",
        "stable_functions": {k: stable_functions[k] for k in sorted(stable_functions)},
        "stable_constants": {k: stable_constants[k] for k in sorted(stable_constants)},
        "experimental_types": sorted(experimental_types),
    }


def check_abi_detailed(baseline, current):
    """Compare current derived ABI snapshot against frozen baseline; return (errors, warnings)."""
    errors = []
    warnings = []
    base_fns = baseline.get("stable_functions", {})
    curr_fns = current.get("stable_functions", {})

    for name, bfn in sorted(base_fns.items()):
        cfn = curr_fns.get(name)
        if cfn is None:
            errors.append(f"ABI break: stable function '{name}' ({bfn['header']}) was deleted or demoted")
            continue
        if cfn.get("header") != bfn.get("header"):
            errors.append(
                f"ABI break: stable function '{name}' moved from {bfn['header']} to {cfn.get('header')}"
            )
        base_sig = bfn.get("signature", "")
        curr_sig = cfn.get("signature", "")
        base_norm = normalize_c_signature(base_sig)
        curr_norm = normalize_c_signature(curr_sig)
        if curr_norm != base_norm:
            errors.append(
                f"ABI break: stable function '{name}' signature changed:\n"
                f"    baseline:   {base_sig}\n"
                f"    current:    {curr_sig}\n"
                f"    normalized: {base_norm} -> {curr_norm}"
            )
        elif curr_sig != base_sig:
            warnings.append(
                f"ABI warning: stable function '{name}' parameter name or formatting changed "
                f"(types unchanged):\n"
                f"    baseline: {base_sig}\n"
                f"    current:  {curr_sig}"
            )

    base_consts = baseline.get("stable_constants", {})
    curr_consts = current.get("stable_constants", {})
    for cname, bc in sorted(base_consts.items()):
        cc = curr_consts.get(cname)
        if cc is None:
            errors.append(f"ABI break: stable constant '{cname}' ({bc['header']}) was deleted or demoted")
            continue
        if cc.get("value") != bc.get("value"):
            errors.append(
                f"ABI break: stable constant '{cname}' value changed from {bc['value']!r} to {cc.get('value')!r}"
            )

    # RFC-0021 §4.5: zero back-references from any current stable function to any experimental type.
    exp_types = sorted(set(current.get("experimental_types", [])))
    if exp_types:
        exp_pat = re.compile(r"\b(" + "|".join(re.escape(t) for t in exp_types) + r")\b")
        for name, cfn in sorted(curr_fns.items()):
            m = exp_pat.search(cfn.get("signature", ""))
            if m:
                errors.append(
                    f"ABI break: stable function '{name}' ({cfn.get('header')}) references "
                    f"experimental type '{m.group(1)}'"
                )

    return errors, warnings


def check_abi(baseline, current):
    """Compare current derived ABI snapshot against frozen baseline; return list of violations."""
    errors, _warnings = check_abi_detailed(baseline, current)
    return errors


def check_struct_experimental_members(root, experimental_types):
    """RFC-0021 §4.5 (2026-12-21 A6): stable aggregates referencing experimental types must tag each member."""
    inc_dir = pathlib.Path(root) / "include" / "lunivect"
    if not inc_dir.is_dir() or not experimental_types:
        return []
    tools_docs = pathlib.Path(__file__).resolve().parents[1] / "docs"
    if str(tools_docs) not in sys.path:
        sys.path.insert(0, str(tools_docs))
    import api_reference  # noqa: E402

    exp_pat = re.compile(r"\b(" + "|".join(re.escape(t) for t in sorted(set(experimental_types))) + r")\b")
    comment_re = re.compile(r"/\*.*?\*/|//.*$")
    errors = []
    for p in sorted(inc_dir.rglob("*.h")):
        rel = p.relative_to(inc_dir).as_posix()
        for it, eff_stab in api_reference.resolve_stability(api_reference.parse(p)):
            if it[0] != "item" or eff_stab != "stable":
                continue
            _, name, code, _comment = it
            stripped_lead = code.lstrip()
            if not stripped_lead.startswith(("typedef struct", "typedef union", "struct ", "union ")):
                continue
            if "{" not in code:
                continue
            prev_exp = False
            in_body = False
            in_block_cmt = False
            block_cmt_exp = False
            for raw_ln in code.splitlines():
                if not in_body:
                    if "{" in raw_ln:
                        in_body = True
                    continue
                if in_block_cmt:
                    if "@stability experimental" in raw_ln:
                        block_cmt_exp = True
                    end_idx = raw_ln.find("*/")
                    if end_idx >= 0:
                        in_block_cmt = False
                        rest = comment_re.sub("", raw_ln[end_idx + 2:]).strip()
                        if block_cmt_exp:
                            prev_exp = True
                        block_cmt_exp = False
                        if not rest:
                            continue
                        clean = rest
                    else:
                        continue
                else:
                    if "@stability experimental" in raw_ln:
                        prev_exp = True
                    stripped_no_single = comment_re.sub("", raw_ln)
                    open_idx = stripped_no_single.find("/*")
                    if open_idx >= 0:
                        in_block_cmt = True
                        block_cmt_exp = ("@stability experimental" in stripped_no_single[open_idx:])
                        before = stripped_no_single[:open_idx].strip()
                        if not before:
                            continue
                        clean = before
                    else:
                        clean = stripped_no_single.strip()
                        if not clean:
                            continue
                m = exp_pat.search(clean)
                if m:
                    if "@stability experimental" not in raw_ln and not prev_exp:
                        errors.append(
                            f"ABI break: stable aggregate '{name}' (lunivect/{rel}) member "
                            f"'{clean}' references experimental type '{m.group(1)}' "
                            f"without '@stability experimental' annotation"
                        )
                prev_exp = False
    return errors


def check_repo_abi(root, allow_missing_baseline=False):
    """Entry point called by check_repo.py. Fails closed when specs/abi-1.0.json is missing
    unless allow_missing_baseline=True (for synthetic minimal-directory unit tests)."""
    root = pathlib.Path(root)
    baseline_path = root / "specs" / "abi-1.0.json"
    schema_path = root / "schemas" / "api.schema.json"
    errors = []
    if not baseline_path.is_file():
        if not allow_missing_baseline:
            errors.append("specs/abi-1.0.json is missing (ABI gate cannot be skipped)")
        # Even without a baseline, still enforce Rule 4 (stable -> experimental back-reference) if schema exists.
        if schema_path.is_file():
            try:
                api_schema = json.loads(schema_path.read_text(encoding="utf-8"))
                current = derive_from_api_schema(api_schema)
                empty_base = {"stable_functions": {}, "stable_constants": {}}
                r4_errors, _ = check_abi_detailed(empty_base, current)
                errors.extend(r4_errors)
                errors.extend(check_struct_experimental_members(root, current.get("experimental_types", [])))
            except (OSError, ValueError, KeyError) as exc:
                errors.append(f"ABI check failed to load schemas/api.schema.json: {exc}")
        return errors
    if not schema_path.is_file():
        return ["specs/abi-1.0.json exists but schemas/api.schema.json is missing"]
    try:
        baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
        api_schema = json.loads(schema_path.read_text(encoding="utf-8"))
        current = derive_from_api_schema(api_schema)
    except (OSError, ValueError, KeyError) as exc:
        return [f"ABI check failed to load inputs: {exc}"]
    det_errors, warnings = check_abi_detailed(baseline, current)
    det_errors.extend(check_struct_experimental_members(root, current.get("experimental_types", [])))
    for k in find_experimental_only_widget_constants(root, baseline.get("stable_constants", {})):
        det_errors.append(
            f"ABI break: baseline stable constant '{k}' belongs exclusively to experimental widget metadata"
        )
    for w in warnings:
        print(w, file=sys.stderr)
    return det_errors


def find_experimental_only_widget_constants(root, const_names):
    """Return sorted constant names belonging exclusively to experimental widgets in metadata/widgets.

    Covers LNV_WIDGET_*, LNV_PROP_* (including attached properties and enum values),
    LNV_UI_EVENT_* (stripping leading `on`), and LNV_ROLE_* (including virtual sub-item roles).
    """
    wdir = pathlib.Path(root) / "metadata" / "widgets"
    if not wdir.is_dir():
        return []
    owners = {}
    for p in sorted(wdir.glob("*.json")):
        try:
            d = json.loads(p.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        stab = d.get("stability", "stable")
        wname = d.get("name", "")
        if wname:
            wmacro = "LNV_WIDGET_" + re.sub(r"([a-z]|[0-9](?!D(?![a-z])))([A-Z])", r"\1_\2", wname).upper()
            owners.setdefault(wmacro, set()).add(stab)
        sem = d.get("semantics") or {}
        if sem.get("role"):
            rmacro = "LNV_ROLE_" + sem["role"].upper()
            owners.setdefault(rmacro, set()).add(stab)
            for suffix in ("_ITEM", "_ROW", "_CELL", "_HEADER"):
                owners.setdefault(rmacro + suffix, set()).add(stab)
        for prop in list(d.get("properties", [])) + list(d.get("attachedProperties", [])):
            pname = prop.get("name", "")
            if not pname:
                continue
            pmacro = "LNV_PROP_" + re.sub(r"([a-z]|[0-9](?!D(?![a-z])))([A-Z])", r"\1_\2", pname).upper()
            owners.setdefault(pmacro, set()).add(stab)
            for v in prop.get("values", []):
                vmacro = pmacro + "_" + re.sub(r"([a-z]|[0-9](?!D(?![a-z])))([A-Z])", r"\1_\2", v).upper()
                owners.setdefault(vmacro, set()).add(stab)
        for ev in d.get("events", []):
            ename = ev.get("name", "")
            if not ename:
                continue
            if ename.startswith("on") and len(ename) > 2 and ename[2].isupper():
                ename = ename[2:]
            emacro = "LNV_UI_EVENT_" + re.sub(r"([a-z]|[0-9](?!D(?![a-z])))([A-Z])", r"\1_\2", ename).upper()
            owners.setdefault(emacro, set()).add(stab)
    return sorted(k for k in const_names if k in owners and "stable" not in owners[k])


def write_baseline(path, snapshot):
    path.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(snapshot, indent=2, ensure_ascii=False) + "\n"
    path.write_bytes(text.encode("utf-8"))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(pathlib.Path(__file__).resolve().parents[2]))
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="Verify schemas/api.schema.json against specs/abi-1.0.json")
    mode.add_argument("--export-baseline", action="store_true", help="Write fresh specs/abi-1.0.json from schemas/api.schema.json")
    mode.add_argument("--update-additive", action="store_true", help="Verify zero breaking changes and append new stable items")
    args = ap.parse_args(argv)

    root = pathlib.Path(args.root)
    schema_path = root / "schemas" / "api.schema.json"
    baseline_path = root / "specs" / "abi-1.0.json"

    api_schema = json.loads(schema_path.read_text(encoding="utf-8"))
    current = derive_from_api_schema(api_schema)

    if args.export_baseline:
        errs, _warns = check_abi_detailed({"stable_functions": {}, "stable_constants": {}}, current)
        if errs:
            print("ABI export FAILED:")
            for e in errs:
                print("  " + e)
            return 1
        write_baseline(baseline_path, current)
        print(
            f"check_abi: wrote {baseline_path} "
            f"({len(current['stable_functions'])} stable functions, "
            f"{len(current['stable_constants'])} stable constants, "
            f"{len(current['experimental_types'])} experimental types)"
        )
        return 0

    if not baseline_path.is_file():
        print(f"check_abi: missing baseline {baseline_path}", file=sys.stderr)
        return 1
    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    errs, warns = check_abi_detailed(baseline, current)
    errs.extend(check_struct_experimental_members(root, current.get("experimental_types", [])))
    for k in find_experimental_only_widget_constants(root, baseline.get("stable_constants", {})):
        errs.append(
            f"ABI break: baseline stable constant '{k}' belongs exclusively to experimental widget metadata"
        )
    for w in warns:
        print(w, file=sys.stderr)
    if errs:
        print("ABI check FAILED:")
        for e in errs:
            print("  " + e)
        return 1

    if args.update_additive:
        base_const_names = set(baseline.get("stable_constants", {}))
        new_const_names = [k for k in current["stable_constants"] if k not in base_const_names]
        bad_new = find_experimental_only_widget_constants(root, new_const_names)
        if bad_new:
            print("ABI update-additive FAILED (experimental-only widget constants must not enter stable baseline):")
            for k in bad_new:
                print(f"  {k}")
            return 1
        added_fns = len(current["stable_functions"]) - len(baseline.get("stable_functions", {}))
        added_consts = len(current["stable_constants"]) - len(baseline.get("stable_constants", {}))
        write_baseline(baseline_path, current)
        print(
            f"check_abi: updated {baseline_path} additively "
            f"(+{added_fns} functions, +{added_consts} constants)"
        )
        return 0

    warn_note = f", {len(warns)} parameter-name warning(s)" if warns else ""
    print(
        f"ABI check passed: {len(baseline['stable_functions'])} baseline functions, "
        f"{len(baseline['stable_constants'])} baseline constants, "
        f"{len(current['experimental_types'])} experimental types (0 back-references{warn_note})."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
