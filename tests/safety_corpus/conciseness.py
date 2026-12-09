#!/usr/bin/env python3
"""Conciseness metric for the safety corpus safe/ programs.

Counts, per program and in total, for six versions of each program:

  seen-legacy    safe/<p>/legacy.seen      Seen as written before the safety rules (aliasing, manual free)
  seen-measured  safe/<p>/main.seen        the version the corpus runner compiles
  seen-explicit  seen_explicit/<p>/main.seen   new rules, every convention word written
  seen-inferred  safe/<p>/main.seen        new rules with the ergonomics decisions; the
                                           measured sources are the inferred sources, so
                                           this row reads the same files as seen-measured
  kotlin         kotlin/<p>/Main.kt           idiomatic Kotlin
  rust           safe/<p>/workaround.rs       the Rust version that compiles

Columns:
  loc     non-blank lines that are not only a comment
  conv    convention words (Seen: ref/own/borrow/move as parameter, receiver,
          function-type, binding, loop or result convention; Rust: `&` and
          `&mut` reference sigils; Kotlin: none exist)
  life    lifetime annotations (Rust `'a`)
  clone   explicit copies (`.clone()`, `Rc::clone(`)
  unsafe  `unsafe` occurrences
  annot   annotations (`@name`, `#[...]`)
  free    manual frees (`.free()`, `drop(`)
  indir   tokens that exist only to share or check references
          (Seen: `Link<`, `link(`, `Pool<`; Rust: Rc/RefCell/Weak/Cell names,
          `.borrow()`, `.borrow_mut()`, `.upgrade()`, `.unwrap()`, `.get()`,
          `.set(`; Kotlin: `lateinit`, `!!`)

Usage:
  conciseness.py [--corpus DIR] [--root DIR] [--format md|tsv]

--corpus holds safe/ (from the safety/corpus branch); --root holds kotlin/
and seen_explicit/. Both default to this script's directory.
"""

import argparse
import os
import re
import sys

PROGRAMS = [
    "cache_ref_while_insert", "callback_mutating_state", "doubly_linked_list",
    "entities_cross_refs", "graph_cycles", "method_during_iteration",
    "observer", "self_referential", "tree_parent_pointers", "two_mut_elements",
]

VERSIONS = [
    ("seen-legacy", "corpus", "safe/{p}/legacy.seen", "seen"),
    ("seen-measured", "corpus", "safe/{p}/main.seen", "seen"),
    ("seen-explicit", "root", "seen_explicit/{p}/main.seen", "seen"),
    ("seen-inferred", "corpus", "safe/{p}/main.seen", "seen"),
    ("kotlin", "root", "kotlin/{p}/Main.kt", "kotlin"),
    ("rust", "corpus", "safe/{p}/workaround.rs", "rust"),
]

COLUMNS = ["loc", "conv", "life", "clone", "unsafe", "annot", "free", "indir"]

STRING = re.compile(r'"(?:\\.|[^"\\])*"')
CHAR = re.compile(r"'(?:\\.|[^'\\])'")


def code_lines(text):
    """Lines with comments and string/char literal contents removed."""
    out = []
    for raw in text.splitlines():
        line = STRING.sub('""', raw)
        line = CHAR.sub("''", line)
        cut = line.find("//")
        if cut >= 0:
            line = line[:cut]
        if line.strip():
            out.append(line)
    return out


def count(pattern, lines):
    rx = re.compile(pattern)
    return sum(len(rx.findall(line)) for line in lines)


SEEN_CONV = [
    r"\b(?:ref|own|borrow|move)\s+(?:this|self)\b",
    r"[(,]\s*(?:ref|own|borrow|move)\s+[a-z_]\w*\s*:",
    r"[(,]\s*(?:ref|own|borrow|move)\s+[A-Z(]",
    r"\bfor\s+ref\s",
    r"^\s*ref\s+\w+\s*[:=]",
    r"\br:\s*(?:borrow|ref)\b",
]


def metrics(lang, text):
    lines = code_lines(text)
    m = dict.fromkeys(COLUMNS, 0)
    m["loc"] = len(lines)
    m["unsafe"] = count(r"\bunsafe\b", lines)
    if lang == "seen":
        m["conv"] = sum(count(p, lines) for p in SEEN_CONV)
        m["clone"] = count(r"\.clone\(\)", lines)
        m["annot"] = count(r"(?<![\w.])@\w+", lines)
        m["free"] = count(r"\.free\(\)", lines)
        m["indir"] = count(r"\bLink<|\blink\(|\bPool<", lines)
    elif lang == "kotlin":
        m["clone"] = count(r"\.copy\(", lines)
        m["annot"] = count(r"(?<![\w.])@\w+", lines)
        m["indir"] = count(r"\blateinit\b|!!", lines)
    elif lang == "rust":
        m["conv"] = count(r"&(?!&)", lines) - count(r"&\s*&", lines)
        m["life"] = count(r"(?<=[<&,\s])'[a-z_]\w*(?![\w'])", lines)
        m["clone"] = count(r"\.clone\(\)|\bRc::clone\(", lines)
        m["annot"] = count(r"#!?\[", lines)
        m["free"] = count(r"\bdrop\(", lines)
        m["indir"] = count(
            r"\bRc\b|\bRefCell\b|\bWeak\b|\bCell\b|\.borrow\(\)|"
            r"\.borrow_mut\(\)|\.upgrade\(\)|\.unwrap\(\)|\.get\(\)|\.set\(",
            lines)
    return m


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus", default=here)
    ap.add_argument("--root", default=here)
    ap.add_argument("--format", choices=["md", "tsv"], default="md")
    args = ap.parse_args()
    bases = {"corpus": args.corpus, "root": args.root}

    table = {}
    missing = []
    for p in PROGRAMS:
        for name, base, pattern, lang in VERSIONS:
            path = os.path.join(bases[base], pattern.format(p=p))
            if not os.path.exists(path):
                missing.append(path)
                continue
            with open(path, encoding="utf-8") as f:
                table[(p, name)] = metrics(lang, f.read())
    if missing:
        sys.stderr.write("missing:\n  " + "\n  ".join(missing) + "\n")
        return 1

    totals = {name: dict.fromkeys(COLUMNS, 0) for name, *_ in VERSIONS}
    for (p, name), m in table.items():
        for c in COLUMNS:
            totals[name][c] += m[c]

    if args.format == "tsv":
        print("\t".join(["program", "version"] + COLUMNS))
        for p in PROGRAMS + ["TOTAL"]:
            for name, *_ in VERSIONS:
                m = totals[name] if p == "TOTAL" else table[(p, name)]
                print("\t".join([p, name] + [str(m[c]) for c in COLUMNS]))
        return 0

    print("## Totals over the 10 safe programs\n")
    print("| version | " + " | ".join(COLUMNS) + " |")
    print("|---|" + "---|" * len(COLUMNS))
    for name, *_ in VERSIONS:
        print("| " + name + " | " +
              " | ".join(str(totals[name][c]) for c in COLUMNS) + " |")
    kotlin = totals["kotlin"]["loc"]
    print("\nLines relative to Kotlin: " + ", ".join(
        "%s %+.0f%%" % (name, 100.0 * (totals[name]["loc"] - kotlin) / kotlin)
        for name, *_ in VERSIONS if name != "kotlin"))
    print("\n## Lines per program\n")
    print("| program | " + " | ".join(n for n, *_ in VERSIONS) + " |")
    print("|---|" + "---|" * len(VERSIONS))
    for p in PROGRAMS:
        print("| " + p + " | " + " | ".join(
            str(table[(p, n)]["loc"]) for n, *_ in VERSIONS) + " |")
    print("\n## Convention words / indirection tokens per program\n")
    print("| program | " + " | ".join(n for n, *_ in VERSIONS) + " |")
    print("|---|" + "---|" * len(VERSIONS))
    for p in PROGRAMS:
        print("| " + p + " | " + " | ".join(
            "%d / %d" % (table[(p, n)]["conv"], table[(p, n)]["indir"])
            for n, *_ in VERSIONS) + " |")
    return 0


if __name__ == "__main__":
    sys.exit(main())
