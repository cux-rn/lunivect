#!/usr/bin/env python3
"""Brings the sources of a program from the names of 0.x to those of 1.0.

    python tools/migrate/migrate.py my_program/             say what would change, and change nothing
    python tools/migrate/migrate.py my_program/ --write     do it
    python tools/migrate/migrate.py my_program/ --only C5,C6

What it changes comes from a table, to-1.0.json next to this file, in groups (`id`, `why`) of

    names       an identifier and its new name, wherever it stands in C, C++, Objective-C, Swift and Markdown, comments too
    calls       {"lnv_f": {"count": 3, "to": "{1}, {2}"}}: a call with that many arguments gets these instead. The number has to
                change, or a second run would do it again; the table is refused otherwise
    callbacks   {"LnvXFn": {"from": ["void *", "LnvX *"], "to": [1, 0]}}: a function with parameters of exactly these types gets
                them in the other order, and so do the calls of it in the same file. With "near": ["lnv_g", "LnvXFn"] only if one
                statement of the file has the function and one of these words: many functions take a `void *` and a number
    look        {"lnv_f": "what is different"}: nobody can change this without knowing what the program means. File and line are
                listed, and nothing is written. These are the ones that compile and do something else: look at every one

A call that is not what the table expects (another number of arguments, half of it in a macro) is listed, too.
The ends of lines and the encoding of a file stay what they are. Commit before --write: that is the way back.
SPDX-License-Identifier: MIT
"""
import argparse
import json
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
CODE = (".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".inl", ".m", ".mm", ".swift", ".md")
SKIP_FOLDERS = {".git", ".vs", ".idea", "node_modules", "third_party", "CMakeFiles", ".claude"}
_TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|[()\[\]{},]', re.S)


class TableError(Exception):
    pass


def load_table(path):
    groups = json.loads(pathlib.Path(path).read_text(encoding="utf-8"))["groups"]
    seen, ids = {}, set()
    for g in groups:
        if g["id"] in ids:
            raise TableError(f"two groups are called {g['id']}")
        ids.add(g["id"])
        for old, new in g.get("names", {}).items():
            if old in seen:
                raise TableError(f"{old} has two new names, in {seen[old]} and in {g['id']}")
            if old == new or not re.fullmatch(r"\w+", old) or not re.fullmatch(r"\w+", new):
                raise TableError(f"{g['id']}: {old} -> {new} is not a change of a name")
            seen[old] = g["id"]
        for name, c in g.get("calls", {}).items():
            if len(_split(c["to"])) == c["count"]:
                raise TableError(f"{g['id']}: {name} has {c['count']} arguments before and after, so a second run would change it again")
        for name, c in g.get("callbacks", {}).items():
            if sorted(c["to"]) != list(range(len(c["from"]))):
                raise TableError(f"{g['id']}: {name}: `to` has to name every parameter once")
            if not any("Lnv" in t for t in c["from"]) and not c.get("near"):
                raise TableError(f"{g['id']}: {name}: any function can have these types; say with `near` what it is used with")
            if [_type(c["from"][i]) for i in c["to"]] == [_type(t) for t in c["from"]]:
                raise TableError(f"{g['id']}: {name}: the types are the same in the other order, so nobody can tell whether it is done")
    return groups


def _end(text, at):
    """`at` is behind a `(`: where its `)` is, or -1. Brackets in strings and comments do not count."""
    depth = 1
    for m in _TOKEN.finditer(text, at):
        c = m.group(0)
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
            if depth == 0:
                return m.start() if c == ")" else -1
    return -1


def _split(text):
    """The arguments in `text`, with the spaces around them. Nothing but spaces is no argument."""
    if not text.strip():
        return []
    parts, depth, begin = [], 0, 0
    for m in _TOKEN.finditer(text):
        c = m.group(0)
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif c == "," and depth == 0:
            parts.append(text[begin:m.start()])
            begin = m.end()
    parts.append(text[begin:])
    return parts


def _in_order(parts, wanted):
    """`wanted`, texts without spaces, in the places of `parts`: the first stands where the first stood, and so on."""
    lead = [p[:len(p) - len(p.lstrip())] for p in parts]
    tail = parts[-1][len(parts[-1].rstrip()):] if parts else ""
    return ",".join((lead[i] if i < len(lead) else " ") + w for i, w in enumerate(wanted)) + (tail if wanted else "")


def _type(parameter):
    """`const LnvX *change` -> `const LnvX*`; the name of the parameter, comments and spaces do not count."""
    p = re.sub(r"/\*.*?\*/|//[^\n]*", " ", parameter, flags=re.S)
    words = re.findall(r"\w+|\*", p)
    known = {"const", "void", "struct", "unsigned", "signed", "int", "char", "bool", "float", "double", "long", "short"}
    if len(words) > 1 and re.fullmatch(r"\w+", words[-1]) and words[-1] not in known and \
            (words[-2] == "*" or words[-2] not in {"const", "struct", "unsigned", "signed"}):
        words.pop()
    return " ".join(words)


class File:
    """What the table says about the text of one file."""

    def __init__(self, groups, name, text):
        self.groups, self.name, self.text = groups, name, text
        self.changes, self.looks = [], []    # (line, group, text)

    def _line(self, at):
        return self.text.count("\n", 0, at) + 1

    def run(self):
        if not re.search(r"lnv_|Lnv|LNV_", self.text):
            return self.text
        for g in self.groups:          # before any name changes: a new name can be the old one of something else
            for name, why in g.get("look", {}).items():
                for m in re.finditer(rf"\b{name}\b", self.text):
                    self.looks.append((self._line(m.start()), g["id"], f"{name}: {why}"))
        for g in self.groups:
            for name, c in g.get("callbacks", {}).items():
                self._callback(g["id"], name, c)
            for name, c in g.get("calls", {}).items():
                self._calls(g["id"], rf"\b{name}\b", c["count"], lambda args, c=c: [
                    re.sub(r"\{(\d+)\}", lambda m: args[int(m.group(1))].strip(), t.strip()) for t in _split(c["to"])], name)
        names = {old: (new, g["id"]) for g in self.groups for old, new in g.get("names", {}).items()}
        if names:
            def rename(m):
                new, group = names[m.group(0)]
                self.changes.append((m.string.count("\n", 0, m.start()) + 1, group, f"{m.group(0)} -> {new}"))
                return new
            self.text = re.sub(r"\b(?:" + "|".join(sorted(map(re.escape, names), key=len, reverse=True)) + r")\b", rename, self.text)
        return self.text

    def _calls(self, group, pattern, count, make, label):
        """Backwards, so that a call in an argument of another one is done first and no place moves."""
        for m in reversed(list(re.finditer(pattern + r"(\s*)\(", self.text))):
            at = m.end()
            end = _end(self.text, at)
            parts = _split(self.text[at:end]) if end >= 0 else None
            if parts is None or len(parts) != count:
                if parts is None or len(_split(self._wanted(group, label))) != len(parts):
                    self.looks.append((self._line(m.start()), group, f"{label}: {count} arguments expected"))
                continue
            self.changes.append((self._line(m.start()), group, f"{label}(...): other arguments"))
            self.text = self.text[:at] + _in_order(parts, make(parts)) + self.text[end:]

    def _wanted(self, group, label):
        for g in self.groups:
            if g["id"] == group and label in g.get("calls", {}):
                return g["calls"][label]["to"]
        return ""

    def _near(self, name, words):
        one, any_of = re.compile(rf"\b{name}\b"), re.compile(r"\b(?:" + "|".join(words) + r")\b")
        return any(one.search(s) and any_of.search(s) for s in re.split(r"[;{}]", self.text))

    def _callback(self, group, kind, c):
        want = [_type(t) for t in c["from"]]
        done = []
        for m in reversed(list(re.finditer(r"\b(\w+)\s*\((?=[^()]*\))", self.text))):
            at = m.end()
            end = _end(self.text, at)
            parts = _split(self.text[at:end])
            if len(parts) != len(want) or [_type(p) for p in parts] != want:
                continue
            before = self.text[self.text.rfind("\n", 0, m.start()) + 1:m.start()]
            if not re.search(r"[\w*]\s*$", before) or re.search(r"\b(return|else)\s*$", before):
                continue                 # an argument list and not one of parameters
            if c.get("near") and not self._near(m.group(1), c["near"]):
                if re.search(r"\b(?:" + "|".join(c["near"]) + r")\b", self.text):      # without, it has nothing to do with Lunivect
                    self.looks.append((self._line(m.start()), group, f"{m.group(1)}: is this a {kind}? It has the types of one"))
                continue
            self.changes.append((self._line(m.start()), group, f"{m.group(1)}: the parameters of {kind}"))
            self.text = self.text[:at] + _in_order(parts, [parts[i].strip() for i in c["to"]]) + self.text[end:]
            done.append((m.group(1), [_type(parts[i]) for i in c["to"]]))
        for name, now in {n: t for n, t in done}.items():
            for m in reversed(list(re.finditer(rf"\b{name}\s*\(", self.text))):
                at = m.end()
                end = _end(self.text, at)
                parts = _split(self.text[at:end]) if end >= 0 else []
                if len(parts) != len(want) or [_type(p) for p in parts] == now:
                    continue             # the declaration that has just been changed
                self.changes.append((self._line(m.start()), group, f"{name}(...): a call of it"))
                self.text = self.text[:at] + _in_order(parts, [parts[i].strip() for i in c["to"]]) + self.text[end:]


def files_in(paths):
    for p in map(pathlib.Path, paths):
        if p.is_file():
            yield p
        elif p.is_dir():
            for f in sorted(p.rglob("*")):
                if f.suffix.lower() in CODE and f.is_file() and not SKIP_FOLDERS & set(f.relative_to(p).parts[:-1]):
                    yield f
        else:
            raise FileNotFoundError(p)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("paths", nargs="+", help="files and folders")
    ap.add_argument("--write", action="store_true", help="change the files; without it they are only listed")
    ap.add_argument("--table", default=str(HERE / "to-1.0.json"))
    ap.add_argument("--only", help="groups of the table, with commas")
    args = ap.parse_args(argv)
    try:
        groups = load_table(args.table)
        if args.only:
            only = args.only.split(",")
            if set(only) - {g["id"] for g in groups}:
                raise TableError(f"no such group: {', '.join(sorted(set(only) - {g['id'] for g in groups}))}")
            groups = [g for g in groups if g["id"] in only]
        every = list(files_in(args.paths))
    except (TableError, FileNotFoundError, OSError, ValueError, KeyError) as e:
        print(f"migrate: {e}", file=sys.stderr)
        return 2
    changes = looks = touched = 0
    for path in every:
        raw = path.read_bytes()
        text = raw.decode("utf-8", errors="surrogateescape")
        f = File(groups, str(path), text)
        new = f.run()
        for line, group, what in sorted(f.changes):
            print(f"{path}:{line}: [{group}] {what}")
        for line, group, what in sorted(f.looks):
            print(f"{path}:{line}: [{group}] LOOK: {what}")
        changes += len(f.changes)
        looks += len(f.looks)
        if new != text:
            touched += 1
            if args.write:
                path.write_bytes(new.encode("utf-8", errors="surrogateescape"))
    print(f"migrate: {changes} changes in {touched} of {len(every)} files{'' if args.write else ', nothing written'}; {looks} places to look at")
    if looks:
        print("migrate: where it says LOOK the program can compile and do something else: docs/migration/0.x-to-1.0.md")
    return 0


if __name__ == "__main__":
    sys.exit(main())
