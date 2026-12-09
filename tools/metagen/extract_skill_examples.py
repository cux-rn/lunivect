#!/usr/bin/env python3
"""Extract C code blocks from SKILL.md into standalone C17 compilation units (T2-AI-01).

Every ```c block in SKILL.md is written to <out>/skill_ex_<NN>.c (renaming any `int main(`
to `int lnv_skill_example_<NN>_main(`) along with a tiny driver `<out>/skill_examples_main.c`
so CMake compiles and links all SKILL.md examples against Lunivect::App with strict warnings.
SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import sys

FENCE_C_RE = re.compile(r"^```c\s*\n(.*?)^```\s*$", re.MULTILINE | re.DOTALL)
MAIN_DEF_RE = re.compile(r"\bint\s+main\s*\(")


def extract_c_blocks(markdown_text):
    return [m.group(1) for m in FENCE_C_RE.finditer(markdown_text)]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--skill", type=pathlib.Path, required=True, help="Path to SKILL.md")
    ap.add_argument("--out", type=pathlib.Path, required=True, help="Output directory for generated C files")
    a = ap.parse_args(argv)

    text = a.skill.read_text(encoding="utf-8")
    blocks = extract_c_blocks(text)
    if not blocks:
        print(f"extract_skill_examples: no ```c blocks found in {a.skill}", file=sys.stderr)
        return 1

    a.out.mkdir(parents=True, exist_ok=True)
    # Remove any stale generated files when example count changes.
    for old in a.out.glob("skill_ex_*.c"):
        old.unlink()

    decls = []
    refs = []
    for idx, src in enumerate(blocks):
        renamed = MAIN_DEF_RE.sub(f"int lnv_skill_example_{idx:02d}_main(", src)
        # Ensure every compilation unit exports at least one non-static sentinel if needed.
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
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
