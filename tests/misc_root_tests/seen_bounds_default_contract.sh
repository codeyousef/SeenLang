#!/usr/bin/env bash
# FEL-3115: array, string and buffer indexing is bounds-checked by default.
#
# Proves, with the compiler under test:
#   - every indexing path stops the program on an out-of-range read or write,
#     reporting the index, the length and (for compiler-emitted checks) the
#     source file and line, with a non-zero exit;
#   - in-range code prints the same result with checks, with --no-bounds-check
#     and with the still-accepted --bounds-check;
#   - --no-bounds-check removes the compiler-emitted checks;
#   - a counted loop over an array's own length has its check elided, while a
#     shifted subscript in the same shape keeps its guard.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-bounds-default
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/bounds-default.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=bounds-default
FIXTURE_RUN_SECONDS=30
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
FIXTURES="$ROOT_DIR/tests/fixtures/fel-3115"

fail() {
    echo "FAIL: FEL-3115 bounds checks by default: $*" >&2
    exit 1
}

# Compile one fixture as <name>-fast with the given extra compiler flags.
build() {
    local name=$1
    shift
    FIXTURE_COMPILE_FLAGS=("$@")
    compile_fixture fast "$name" "$FIXTURES/${name%%@*}.seen" ||
        fail "$name did not compile"
}

# Run a compiled fixture; its exit status is left in RUN_STATUS.
run() {
    RUN_STATUS=0
    run_fixture fast "$1" || RUN_STATUS=$?
    case "$RUN_STATUS" in 124|125|126|137|143) fail "$1 did not run cleanly (status $RUN_STATUS)" ;; esac
}

# expect_trap <fixture> <index> <length> <located: yes|no>
expect_trap() {
    local name=$1 index=$2 length=$3 located=$4 log="$TMP_DIR/$1-fast.log"
    build "$name"
    run "$name"
    [ "$RUN_STATUS" -ne 0 ] || fail "$name: out-of-range access exited 0"
    ! grep -Fq 'unreachable' "$log" || fail "$name: execution continued past the access"
    grep -Fq "index out of bounds: index=$index, length=$length" "$log" ||
        fail "$name: missing index=$index, length=$length in the message"
    if [ "$located" = yes ]; then
        local line
        line=$(grep -n '// TRAP' "$FIXTURES/$name.seen" | cut -d: -f1)
        [ -n "$line" ] || fail "$name: fixture has no TRAP marker"
        grep -Eq "index out of bounds: .* at .*$name\\.seen:$line\$" "$log" ||
            fail "$name: missing source location $name.seen:$line"
    fi
    grep -F 'index out of bounds' "$log" | head -n 1
}

# Compiler-emitted checks: index, length and source location.
expect_trap trap_array_int_read 5 2 yes
expect_trap trap_array_int_write 5 2 yes
expect_trap trap_array_negative_read -1 2 yes
expect_trap trap_array_float_read 5 2 yes
expect_trap trap_array_float_write 5 2 yes
expect_trap trap_array_string_read 5 2 yes
expect_trap trap_array_string_write 5 2 yes
expect_trap trap_array_class_read 5 2 yes
expect_trap trap_array_get_method 5 2 yes
expect_trap trap_array_set_method 5 2 yes
expect_trap trap_string_byte_at 5 4 yes
expect_trap trap_string_char_at 5 4 yes
expect_trap trap_for_in_shrink 1 0 yes
# Runtime-checked buffers: index and length.
expect_trap trap_byte_array_get 3 1 no
expect_trap trap_byte_array_set 3 1 no
expect_trap trap_int32_buffer_get 3 1 no

# The default build carries the guard; the opt-out build does not.
default_ir="$TMP_DIR/trap_array_int_read-fast-ir"
grep -rFq 'call void @seen_bounds_fail(' "$default_ir" ||
    fail 'default build has no compiler-emitted bounds check'
build trap_array_int_read@unchecked --no-bounds-check
unchecked_ir="$TMP_DIR/trap_array_int_read@unchecked-fast-ir"
ls "$unchecked_ir"/*.ll >/dev/null 2>&1 || fail 'opt-out build emitted no module IR'
! grep -rFq 'call void @seen_bounds_fail(' "$unchecked_ir" ||
    fail '--no-bounds-check kept a compiler-emitted bounds check'
! grep -rFq 'call void @seen_bounds_strict_enable(' "$unchecked_ir" ||
    fail '--no-bounds-check kept strict runtime accessors'

# In-range code is unaffected by the default, the opt-out and the old flag.
build in_range
run in_range
[ "$RUN_STATUS" -eq 0 ] || fail "in-range program failed with checks (status $RUN_STATUS)"
expected=$(grep -F 'PASS: in-range' "$TMP_DIR/in_range-fast.log") ||
    fail 'in-range program printed no result'
for variant in --no-bounds-check --bounds-check; do
    build "in_range@$variant" "$variant"
    run "in_range@$variant"
    [ "$RUN_STATUS" -eq 0 ] || fail "in-range program failed with $variant"
    actual=$(grep -F 'PASS: in-range' "$TMP_DIR/in_range@$variant-fast.log") ||
        fail "in-range program printed no result with $variant"
    [ "$actual" = "$expected" ] || fail "in-range result changed with $variant: $actual"
done
echo "$expected"

# A counted loop over the array's own length is proved in range.
build elide_loops
run elide_loops
[ "$RUN_STATUS" -eq 0 ] || fail "elision fixture failed (status $RUN_STATUS)"
grep -Fq 'PASS: elided loops sum=4032 shifted=3906' "$TMP_DIR/elide_loops-fast.log" ||
    fail 'elision fixture printed an unexpected result'
python3 - "$TMP_DIR/elide_loops-fast-ir" <<'PY' || fail 'elision IR evidence'
import re
import sys
from pathlib import Path

functions = {}
for path in sorted(Path(sys.argv[1]).glob('*.ll')):
    for match in re.finditer(r'^define [^\n]+\n.*?^}', path.read_text(), re.MULTILINE | re.DOTALL):
        header = match[0].splitlines()[0]
        for name in ('provedSum', 'provedScale', 'shiftedSum'):
            if name in header:
                functions[name] = match[0]
missing = {'provedSum', 'provedScale', 'shiftedSum'} - set(functions)
if missing:
    raise SystemExit(f'missing fixture functions: {sorted(missing)}')
guard = 'call void @seen_bounds_fail('
for name, marker in (('provedSum', 'read'), ('provedScale', 'write')):
    if f'bounds-proof: canonical zero-to-stable-length {marker}' not in functions[name]:
        raise SystemExit(f'{name}: missing {marker} proof marker')
    if guard in functions[name]:
        raise SystemExit(f'{name}: proved loop still carries a bounds check')
if guard not in functions['shiftedSum']:
    raise SystemExit('shiftedSum: shifted subscript lost its bounds check')
print('proved loops carry no bounds check; the shifted subscript keeps one')
PY

echo 'PASS: FEL-3115 out-of-range reads and writes trap by default, in-range code is unaffected, the opt-out works and proved loops are unchecked'
