#!/usr/bin/env python3
"""Checks for compiler rules that used to live only in agent instructions.

1. Every SeenTokenType variant has its declaration-order ordinal in
   getSeenTokenTypeValueImpl; a missing entry returns 0 and collides with
   IntegerLiteral.
2. Parser code does not call .getTokenType() (a cross-module codegen hazard);
   use checkToken(SeenTokenType.X). Comments and doc blocks are ignored.
3. Every non-extern `fun __name(...) {}` with an empty body, which codegen
   skips as runtime-provided (ir_function_gen.seen), has an explicit
   `declare ... @__name(` in ir_declarations.seen.
4. Every `__name` the code generator declares with a fixed signature is in
   semanticRuntimeIntrinsicNames(), so a program's own `extern fun __name`
   is never emitted as a second declaration.
"""
import re
import sys
from pathlib import Path

ROOT = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parents[2])
SRC = ROOT / "compiler_seen/src"
failures = []


def code_lines(text):
    """Yield (number, line) outside /// doc blocks and with // comments removed."""
    in_doc = False
    for number, line in enumerate(text.splitlines(), 1):
        if line.strip() == "///":
            in_doc = not in_doc
            continue
        if in_doc:
            continue
        yield number, line.split("//", 1)[0]


def token_type_ordinals():
    enum = (SRC / "lexer/token_type.seen").read_text()
    body = re.search(r"enum SeenTokenType\s*\{(.*?)\n\}", enum, re.S).group(1)
    variants = [m.group(1) for _, line in code_lines(body)
                for m in [re.match(r"\s*([A-Z][A-Za-z0-9_]*)\s*,?\s*$", line)] if m]
    mapping_text = (SRC / "codegen/ir_seen_token_types.seen").read_text()
    mapping = {name: int(value) for name, value in
               re.findall(r'memberName == "([A-Za-z0-9_]+)"\s*\{\s*return (\d+)\s*\}', mapping_text)}
    for index, name in enumerate(variants):
        if mapping.get(name) != index:
            failures.append(f"token type {name}: expected ordinal {index}, "
                            f"getSeenTokenTypeValueImpl has {mapping.get(name)}")
    for name in sorted(set(mapping) - set(variants)):
        failures.append(f"token type {name}: mapped but not declared in SeenTokenType")


def parser_get_token_type():
    for path in sorted((SRC / "parser").glob("*.seen")):
        for number, line in code_lines(path.read_text()):
            if ".getTokenType()" in line:
                failures.append(f"{path.relative_to(ROOT)}:{number}: .getTokenType() in parser; "
                                "use checkToken(SeenTokenType.X)")


def skipped_externs_declared():
    declarations = (SRC / "codegen/ir_declarations.seen").read_text()
    declared = set(re.findall(r"declare [^\n]*?@(__[A-Za-z0-9_]+)\(", declarations))
    pattern = re.compile(r"(?<!extern )(?<![A-Za-z0-9_])fun\s+(__[A-Za-z0-9_]+)\s*(?:<[^>]*>)?\s*\([^)]*\)[^{\n]*\{\s*\}")
    for path in sorted(SRC.rglob("*.seen")):
        text = "\n".join(line for _, line in code_lines(path.read_text()))
        for name in pattern.findall(text):
            if name not in declared:
                failures.append(f"{path.relative_to(ROOT)}: fun {name}() {{}} is skipped by "
                                "codegen but has no declare in ir_declarations.seen")


def fixed_declares_are_intrinsics():
    registry = (SRC / "typechecker/semantic_registry.seen").read_text()
    body = re.search(r"fun semanticRuntimeIntrinsicNames\(\)[^{]*\{(.*?)\n\}", registry, re.S).group(1)
    names = set(re.findall(r"__[A-Za-z0-9_]+", body))
    for path in sorted((SRC / "codegen").rglob("*.seen")):
        text = "\n".join(line for _, line in code_lines(path.read_text()))
        for name in sorted(set(re.findall(r'"declare [^"\n]*?@(__[A-Za-z0-9_]+)\(', text)) - names):
            failures.append(f"{path.relative_to(ROOT)}: @{name} has a fixed declare but is not in "
                            "semanticRuntimeIntrinsicNames()")


token_type_ordinals()
parser_get_token_type()
skipped_externs_declared()
fixed_declares_are_intrinsics()
for failure in failures:
    print("FAIL:", failure)
if failures:
    sys.exit(1)
print("PASS: agent rules (token ordinals, parser token access, skipped extern declares, runtime intrinsics)")
