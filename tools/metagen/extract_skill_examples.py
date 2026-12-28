#!/usr/bin/env python3
"""Extract C and .lnvl code blocks from SKILL.md for CI verification (T2-AI-01, T3-AI-02).

- Every ```c block in SKILL.md is written to <out>/skill_ex_<NN>.c (renaming any `int main(`
  to `int lnv_skill_example_<NN>_main(`) along with `<out>/skill_examples_main.c` so CMake
  compiles and links all SKILL.md C examples with strict warnings.
- When `--out-lnvl` is given, every ```lnvl block is written to <out-lnvl>/skill_pattern_<NN>.lnvl`,
  and when `--check-lnvl <layoutc>` is given, every extracted `.lnvl` file is verified with
  `layoutc check` (requiring 0 errors).
SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import subprocess
import sys

FENCE_C_RE = re.compile(r"^```c\s*\n(.*?)^```\s*$", re.MULTILINE | re.DOTALL)
FENCE_LNVL_RE = re.compile(r"^```lnvl\s*\n(.*?)^```\s*$", re.MULTILINE | re.DOTALL)
FILE_NAME_RE = re.compile(r"\A--! lnvl 1\n-- ([a-z0-9_-]+\.lnvl)\n")
MAIN_DEF_RE = re.compile(r"\bint\s+main\s*\(")


def extract_c_blocks(markdown_text):
    return [m.group(1) for m in FENCE_C_RE.finditer(markdown_text)]


def extract_lnvl_blocks(markdown_text):
    return [m.group(1) for m in FENCE_LNVL_RE.finditer(markdown_text)]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--skill", type=pathlib.Path, required=True, help="Path to SKILL.md")
    ap.add_argument("--out", type=pathlib.Path, help="Output directory for generated C files")
    ap.add_argument("--out-lnvl", type=pathlib.Path, help="Output directory for extracted .lnvl files")
    ap.add_argument("--check-lnvl", type=pathlib.Path, help="Path to layoutc binary to check extracted .lnvl files")
    a = ap.parse_args(argv)

    text = a.skill.read_text(encoding="utf-8")

    if a.out is not None:
        blocks = extract_c_blocks(text)
        if not blocks:
            print(f"extract_skill_examples: no ```c blocks found in {a.skill}", file=sys.stderr)
            return 1

        a.out.mkdir(parents=True, exist_ok=True)
        for old in a.out.glob("skill_ex_*.c"):
            old.unlink()

        decls = []
        refs = []
        for idx, src in enumerate(blocks):
            renamed = MAIN_DEF_RE.sub(f"int lnv_skill_example_{idx:02d}_main(", src)
            sentinel = f"int lnv_skill_example_{idx:02d}_compiled(void);"
            body = (
                f"/* Extracted from SKILL.md C example #{idx}; do not edit. SPDX-License-Identifier: MIT */\n"
                f"{renamed.rstrip()}\n\n"
                f"{sentinel}\n"
                f"int lnv_skill_example_{idx:02d}_compiled(void) {{ return 1; }}\n"
            )
            out_file = a.out / f"skill_ex_{idx:02d}.c"
            with open(out_file, "w", encoding="utf-8", newline="\n") as f:
                f.write(body)
            decls.append(f"extern int lnv_skill_example_{idx:02d}_compiled(void);")
            refs.append(f"    total += lnv_skill_example_{idx:02d}_compiled();")

        driver = (
            "/* Driver verifying all SKILL.md C examples compiled and linked. SPDX-License-Identifier: MIT */\n"
            "#include <stdio.h>\n\n"
            + "\n".join(decls)
            + "\n\nint main(void)\n{\n    int total = 0;\n"
            + "\n".join(refs)
            + f"\n    printf(\"SKILL.md C examples compiled & linked: %d\\n\", total);\n"
            + f"    return (total == {len(blocks)}) ? 0 : 1;\n}}\n"
        )
        with open(a.out / "skill_examples_main.c", "w", encoding="utf-8", newline="\n") as f:
            f.write(driver)

        print(f"extract_skill_examples: extracted {len(blocks)} C examples to {a.out}")

    if a.out_lnvl is not None or a.check_lnvl is not None:
        lnvl_blocks = extract_lnvl_blocks(text)
        if not lnvl_blocks:
            print(f"extract_skill_examples: no ```lnvl blocks found in {a.skill}", file=sys.stderr)
            return 1
        out_dir = a.out_lnvl if a.out_lnvl is not None else (a.out / "lnvl" if a.out is not None else pathlib.Path("."))
        out_dir.mkdir(parents=True, exist_ok=True)
        for old in out_dir.glob("skill_pattern_*.lnvl"):
            old.unlink()
        lnvl_files = []
        for idx, src in enumerate(lnvl_blocks):
            out_file = out_dir / f"skill_pattern_{idx + 1:02d}.lnvl"
            with open(out_file, "w", encoding="utf-8", newline="\n") as f:
                f.write(src.rstrip() + "\n")
            lnvl_files.append(out_file)
            named = FILE_NAME_RE.search(src)
            if named is not None:  # another block has it in `uses`
                with open(out_dir / named.group(1), "w", encoding="utf-8", newline="\n") as f:
                    f.write(src.rstrip() + "\n")
        print(f"extract_skill_examples: extracted {len(lnvl_files)} .lnvl patterns to {out_dir}")

        if a.check_lnvl is not None:
            failed = 0
            for lf in lnvl_files:
                proc = subprocess.run([str(a.check_lnvl), "check", str(lf), "--res-root", str(out_dir)],
                                      capture_output=True, text=True)
                if proc.returncode != 0:
                    failed += 1
                    print(f"FAIL layoutc check {lf.name}:\n{proc.stdout}{proc.stderr}", file=sys.stderr)
            if failed:
                print(f"extract_skill_examples: {failed}/{len(lnvl_files)} .lnvl patterns failed layoutc check", file=sys.stderr)
                return 1
            print(f"extract_skill_examples: all {len(lnvl_files)} .lnvl patterns passed layoutc check")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
