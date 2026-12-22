#!/usr/bin/env python3
"""Compare current binary size JSON reports against a main-branch baseline (`T5-PERF-05`).

Accepts JSON outputs from ld_map_size_breakdown.py, nm_size_breakdown.py, or
map_size_breakdown.py, computes exact byte/percentage deltas for file size,
stripped size (when present), sections, and per-module `.text+.rodata/.rdata`,
and writes a Markdown delta table and optional JSON report.

Uses only Python stdlib (zero new dependencies).
SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import json
import pathlib
import sys
from typing import Dict, List, Optional, Tuple


def _unwrap(d: Dict[str, object]) -> Dict[str, object]:
    if "dual_backend" in d and isinstance(d["dual_backend"], dict):
        return d["dual_backend"]  # type: ignore[return-value]
    return d


def _file_bytes(d: Dict[str, object]) -> int:
    u = _unwrap(d)
    for k in ("file_bytes", "exe_bytes"):
        if u.get(k) is not None:
            return int(u[k])  # type: ignore[arg-type]
    return 0


def _stripped_bytes(d: Dict[str, object]) -> Optional[int]:
    u = _unwrap(d)
    val = u.get("stripped_bytes")
    return int(val) if val is not None else None  # type: ignore[arg-type]


def _sections(d: Dict[str, object]) -> Dict[str, int]:
    u = _unwrap(d)
    sec = u.get("section_totals")
    return sec if isinstance(sec, dict) else {}  # type: ignore[return-value]


def _modules(d: Dict[str, object]) -> Dict[str, Dict[str, int]]:
    u = _unwrap(d)
    mods = u.get("modules")
    return mods if isinstance(mods, dict) else {}  # type: ignore[return-value]


def _fmt_delta_b(cur: int, base: int) -> str:
    delta = cur - base
    if base > 0:
        pct = delta * 100.0 / base
        return f"{delta:+,} B ({pct:+.2f}%)"
    return f"{delta:+,} B"


def _fmt_delta_kib(cur: int, base: int) -> str:
    delta = cur - base
    return f"{delta / 1024.0:+.1f} KiB"


def _attribution_sig(d: Dict[str, object]) -> Tuple[object, object]:
    u = _unwrap(d)
    src = u.get("source") if u.get("source") is not None else d.get("source")
    ver = u.get("attribution_version") if u.get("attribution_version") is not None else d.get("attribution_version")
    return (src, ver)


def compute_diff(
    baseline: Dict[str, Dict[str, object]],
    current: Dict[str, Dict[str, object]],
    skipped: Optional[List[str]] = None,
) -> Dict[str, object]:
    configs: Dict[str, object] = {}
    for label, cur_d in current.items():
        base_d = baseline.get(label)
        if base_d is None:
            continue
        bf = _file_bytes(base_d)
        cf = _file_bytes(cur_d)
        bs = _stripped_bytes(base_d)
        cs = _stripped_bytes(cur_d)
        bsec = _sections(base_d)
        csec = _sections(cur_d)
        bmods = _modules(base_d)
        cmods = _modules(cur_d)

        base_sig = _attribution_sig(base_d)
        cur_sig = _attribution_sig(cur_d)
        compatible = (base_sig == cur_sig)
        attr_note = None
        if not compatible:
            attr_note = (
                f"Section and module deltas skipped: attribution changed "
                f"(baseline source={base_sig[0]!r} v={base_sig[1]!r} vs "
                f"current source={cur_sig[0]!r} v={cur_sig[1]!r})."
            )

        mod_deltas = []
        if compatible:
            for mod in sorted(set(bmods.keys()) | set(cmods.keys())):
                bv = int(bmods.get(mod, {}).get("text_plus_rdata", 0))
                cv = int(cmods.get(mod, {}).get("text_plus_rdata", 0))
                if cv != bv:
                    mod_deltas.append({"module": mod, "baseline": bv, "current": cv, "delta": cv - bv})
            mod_deltas.sort(key=lambda r: abs(int(r["delta"])), reverse=True)

        configs[label] = {
            "baseline_commit": base_d.get("commit", "unknown"),
            "current_commit": cur_d.get("commit", "unknown"),
            "attribution_compatible": compatible,
            "attribution_note": attr_note,
            "file_bytes": {"baseline": bf, "current": cf, "delta": cf - bf},
            "stripped_bytes": (
                {"baseline": bs, "current": cs, "delta": cs - bs}
                if (bs is not None and cs is not None)
                else None
            ),
            "sections": (
                {
                    k: {"baseline": int(bsec.get(k, 0)), "current": int(csec.get(k, 0)), "delta": int(csec.get(k, 0)) - int(bsec.get(k, 0))}
                    for k in ("text", "rdata", "data", "bss", "other")
                }
                if compatible
                else None
            ),
            "module_deltas": mod_deltas,
        }
    out: Dict[str, object] = {"configs": configs}
    if skipped:
        out["skipped_missing"] = list(skipped)
    return out


def render_diff_markdown(title: str, diff_data: Dict[str, object], top_n: int = 10) -> str:
    configs = diff_data.get("configs", {})
    skipped = diff_data.get("skipped_missing", [])
    if not isinstance(configs, dict) or not configs:
        msg = f"### {title}\n\n_No matching baseline configs found._\n"
        if skipped:
            msg += f"\n_Skipped missing JSON files: {', '.join(str(x) for x in skipped)}_\n"
        return msg

    base_commits = sorted({str(r.get("baseline_commit", "unknown")) for r in configs.values()})
    cur_commits = sorted({str(r.get("current_commit", "unknown")) for r in configs.values()})
    lines = [
        f"### {title}",
        "",
        f"- Baseline commit: `{', '.join(base_commits)}` | Current commit: `{', '.join(cur_commits)}`",
    ]
    if skipped:
        lines.append(f"- Skipped missing JSON files: `{', '.join(str(x) for x in skipped)}`")
    lines.extend([
        "",
        "| Config | File size (base -> cur) | Delta | Stripped delta | `.text` delta | `.rodata`/`.rdata` delta |",
        "| --- | ---: | ---: | ---: | ---: | ---: |",
    ])
    for label, row in configs.items():
        fb = row["file_bytes"]
        sb = row.get("stripped_bytes")
        sec = row.get("sections")
        s_str = _fmt_delta_b(sb["current"], sb["baseline"]) if sb is not None else "n/a"
        if sec is not None:
            t_str = _fmt_delta_kib(sec["text"]["current"], sec["text"]["baseline"])
            r_str = _fmt_delta_kib(sec["rdata"]["current"], sec["rdata"]["baseline"])
        else:
            t_str = "n/a"
            r_str = "n/a"
        lines.append(
            f"| `{label}` | {fb['baseline']:,} B -> {fb['current']:,} B | "
            f"**{_fmt_delta_b(fb['current'], fb['baseline'])}** | {s_str} | "
            f"{t_str} | {r_str} |"
        )

    for label, row in configs.items():
        if not row.get("attribution_compatible", True) and row.get("attribution_note"):
            lines.extend(["", f"#### `{label}` module deltas", "", f"_{row['attribution_note']}_"])
            continue
        md = row.get("module_deltas", [])
        if not md:
            continue
        lines.extend(["", f"#### `{label}` top module deltas (`.text`+`.rodata`/`.rdata`)", ""])
        lines.append("| Module | Baseline | Current | Delta |")
        lines.append("| --- | ---: | ---: | ---: |")
        for item in md[:top_n]:
            lines.append(
                f"| {item['module']} | {item['baseline'] / 1024.0:.1f} KiB | "
                f"{item['current'] / 1024.0:.1f} KiB | {_fmt_delta_kib(item['current'], item['baseline'])} |"
            )
    lines.append("")
    return "\n".join(lines)


def _parse_kv_files(items: List[str], ap: argparse.ArgumentParser, kind: str) -> Tuple[Dict[str, Dict[str, object]], List[str]]:
    out: Dict[str, Dict[str, object]] = {}
    skipped: List[str] = []
    for item in items:
        if "=" not in item:
            ap.error(f"expected label=path, got {item!r}")
        lbl, p = item.split("=", 1)
        path = pathlib.Path(p)
        if not path.is_file():
            print(f"size_diff: warning: missing {kind} file for '{lbl}': {path}", file=sys.stderr)
            skipped.append(f"{kind}:{lbl}")
            continue
        out[lbl] = json.loads(path.read_text(encoding="utf-8"))
    return out, skipped


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Diff binary size JSON reports against a main baseline.")
    ap.add_argument("--title", default="Size delta vs main", help="Markdown heading")
    ap.add_argument("--baseline", action="append", default=[], help="label=path/to/main.json (repeatable)")
    ap.add_argument("--current", action="append", default=[], help="label=path/to/pr.json (repeatable)")
    ap.add_argument("--top-n", type=int, default=10, help="Max changed modules shown per config")
    ap.add_argument("--json-out", help="Write structured JSON diff")
    ap.add_argument("--md-out", help="Write Markdown diff report")
    args = ap.parse_args(argv)

    base, miss_b = _parse_kv_files(args.baseline, ap, "baseline")
    cur, miss_c = _parse_kv_files(args.current, ap, "current")
    diff_data = compute_diff(base, cur, skipped=miss_b + miss_c)
    md = render_diff_markdown(args.title, diff_data, top_n=args.top_n)

    if args.json_out:
        out_j = pathlib.Path(args.json_out)
        out_j.parent.mkdir(parents=True, exist_ok=True)
        out_j.write_text(json.dumps(diff_data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    if args.md_out:
        out_m = pathlib.Path(args.md_out)
        out_m.parent.mkdir(parents=True, exist_ok=True)
        out_m.write_text(md, encoding="utf-8", newline="\n")
    else:
        sys.stdout.write(md)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
