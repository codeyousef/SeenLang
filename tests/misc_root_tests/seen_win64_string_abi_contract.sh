#!/usr/bin/env bash
# Production Seen Win64 lowering, checked against clang's Windows target C
# signatures. This verifies LLVM IR/COFF emission; it does not run Windows code.
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-win64-string-abi
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_DATA_PATH="$ROOT_DIR/languages"
FIXTURES="$ROOT_DIR/tests/fixtures/win64-string-abi"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/win64-string-abi.XXXXXX")"
trap 'status=$?; [ $status -eq 0 ] && rm -rf -- "$WORK_DIR" || echo "Preserved: $WORK_DIR" >&2; exit $status' EXIT
bash "$ATTESTED_SEEN" "$COMPILER" compile \
    "$ROOT_DIR/compiler_seen/tests/win64_string_abi.seen" "$WORK_DIR/lower" \
    --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 >"$WORK_DIR/driver.log" 2>&1
"$WORK_DIR/lower" "$FIXTURES/module.ll" "$WORK_DIR/lowered.ll"
# This helper invokes LLVMIRGenerator directly, outside production tool
# discovery. Configure it from the same opt that verifies its generated IR.
opt --version > "$WORK_DIR/opt-version.txt"
printf '%s\n' 'unrecognized verifier version' > "$WORK_DIR/invalid-version.txt"
version_status=0
"$WORK_DIR/lower" --source "$FIXTURES/class_methods.seen" \
    "$WORK_DIR/invalid-version.ll" "$WORK_DIR/invalid-version.txt" \
    > "$WORK_DIR/invalid-version.log" 2>&1 || version_status=$?
case "$version_status" in
    124|125|126|127|137|143) exit "$version_status" ;;
esac
if [ "$version_status" -ne 3 ] || [ -e "$WORK_DIR/invalid-version.ll" ]; then
    echo 'FAIL: standalone ABI helper accepted an unknown LLVM coroutine ABI' >&2
    exit 1
fi
"$WORK_DIR/lower" --source "$FIXTURES/class_methods.seen" \
    "$WORK_DIR/class_methods.ll" "$WORK_DIR/opt-version.txt"
clang --target=x86_64-pc-windows-msvc -O0 -S -emit-llvm \
    "$FIXTURES/oracle.c" -o "$WORK_DIR/oracle.ll"
python3 - "$WORK_DIR" <<'PY'
from pathlib import Path
import re
import sys
root = Path(sys.argv[1])
lowered = (root / 'lowered.ll').read_text()
oracle = (root / 'oracle.ll').read_text()
for name, keyword, result, arity, sret in [
    ('seen_echo', 'declare', 'void', 2, True),
    ('seen_size', 'declare', 'i64', 2, False),
    ('seen_user', 'define', 'void', 2, True),
    ('seen_probe', 'define', 'i64', 1, False),
]:
    for text in (lowered, oracle):
        line = next(line for line in text.splitlines()
                    if line.startswith(keyword + ' ') and '@' + name + '(' in line)
        prefix, params = line.split('@' + name + '(', 1)
        assert re.search(r'\b' + result + r'\s*$', prefix), line
        # LLVM sret(type) has parentheses; top-level parameter commas do not.
        params = params[:params.rfind(')')]
        parts = [part.strip() for part in params.split(',')]
        assert len(parts) == arity, line
        assert parts[0].startswith('ptr ' ) or parts[0] == 'ptr', line
        assert ('sret(' in parts[0]) == sret, line
        if arity == 2:
            expected = 'ptr' if sret else 'i64'
            assert parts[1].startswith(expected), line
methods = (root / 'class_methods.ll').read_text()
for name, result, parameter_kinds, sret in [
    ('Label_text', 'void', ('ptr', 'ptr', 'ptr'), True),
    ('Label_make', 'void', ('ptr', 'ptr'), True),
    ('"win64_probe::Label.__seen_static_constant_TITLE"', 'void', ('ptr',), True),
    ('seen_method_probe', 'i64', ('i64', 'ptr'), False),
]:
    for text in (methods, oracle):
        line = next(line for line in text.splitlines()
                    if line.startswith('define ') and '@' + name + '(' in line)
        prefix, params = line.split('@' + name + '(', 1)
        assert re.search(r'\b' + result + r'\s*$', prefix), line
        parts = [part.strip() for part in params[:params.rfind(')')].split(',')]
        assert len(parts) == len(parameter_kinds), line
        assert ('sret(' in parts[0]) == sret, line
        # Explicit class arguments are word handles; the implicit method
        # receiver, String argument copies and hidden sret remain pointers.
        assert all(re.match(r'\b' + kind + r'\b', part)
                   for kind, part in zip(parameter_kinds, parts)), line
# A public sret wrapper must forward the aggregate result from each unchanged
# Seen body into the hidden result pointer. Quoted canonical symbols must be
# rewritten at the definition, its wrapper call, and ordinary call sites.
for symbol in ('Label_text', 'Label_make',
               'win64_probe::Label.__seen_static_constant_TITLE'):
    assert '__seen_w64n.' + symbol in methods, symbol
assert methods.count('ptr %w64.sret, align 8') >= 3
assert 'call %SeenString @Label_make(' not in methods
assert 'call %SeenString @"win64_probe::Label.__seen_static_constant_TITLE"(' not in methods
assert 'alloca %SeenString, align 16' in lowered
assert not re.search(r'%w64\.p\d+ = alloca %SeenString, align 8\b', lowered)
# A value-return readonly declaration cannot keep readonly after it gains sret.
assert re.search(r'declare void @seen_echo\([^\n]+\) nounwind$', lowered, re.M)
print('PASS: production Win64 String pointer/sret ABI and 16-byte argument copies')
PY
opt -passes=verify -disable-output "$WORK_DIR/class_methods.ll"
llc -mtriple=x86_64-pc-windows-msvc -filetype=obj \
    "$WORK_DIR/class_methods.ll" -o "$WORK_DIR/class_methods.obj"
opt -passes=verify -disable-output "$WORK_DIR/lowered.ll"
llc -mtriple=x86_64-pc-windows-msvc -filetype=obj \
    "$WORK_DIR/lowered.ll" -o "$WORK_DIR/lowered.obj"
echo 'PASS: Win64 String LLVM verification and COFF emission (no Windows execution)'
