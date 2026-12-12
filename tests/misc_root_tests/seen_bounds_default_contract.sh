#!/usr/bin/env bash
# FEL-3115: array, string and buffer indexing is bounds-checked by default.
#
# Proves, with the compiler under test:
#   - every indexing path stops the program on an out-of-range read or write,
#     reporting the index, the length and (for compiler-emitted checks) the
#     source file and line, with a non-zero exit;
#   - in-range code is unaffected, and the still-accepted --bounds-check
#     changes nothing; there is no build-wide opt-out;
#   - raw element-pointer indexing inside unsafe is the explicit unchecked form;
#   - a counted loop over an array's own length has its check elided, while a
#     shifted subscript in the same shape keeps its guard.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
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

# expect_range_trap <fixture> <start> <end> <length>
expect_range_trap() {
    local name=$1 log="$TMP_DIR/$1-fast.log"
    build "$name"
    run "$name"
    [ "$RUN_STATUS" -ne 0 ] || fail "$name: out-of-range range exited 0"
    ! grep -Fq 'unreachable' "$log" || fail "$name: execution continued past the range"
    grep -Fq "range out of bounds: start=$2, end=$3, length=$4" "$log" ||
        fail "$name: missing start=$2, end=$3, length=$4 in the message"
    grep -F 'range out of bounds' "$log" | head -n 1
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
expect_trap trap_array_class_write 5 2 yes
expect_trap trap_array_get_method 5 2 yes
expect_trap trap_array_set_method 5 2 yes
expect_trap trap_string_byte_at 5 4 yes
expect_trap trap_string_char_at 5 4 yes
expect_trap trap_for_in_shrink 1 0 yes
expect_trap trap_array_int32_read 5 2 yes
expect_trap trap_array_uint8_write 5 2 yes
expect_trap trap_array_bool_write 5 2 yes
expect_trap trap_while_snapshot 3 3 yes
expect_trap trap_range_predicate 6 6 yes
# Safe code cannot shrink an array a for-in iterates: compile-time rejection.
# The reference check enforces it on migrated code, so check with the old-style
# runner switch off.
status=0
SEEN_INTERNAL_UNMIGRATED_TESTS=0 run_compiler check "$FIXTURES/reject_for_in_shrink.seen" --frozen >"$TMP_DIR/reject_for_in_shrink.log" 2>&1 || status=$?
[ "$status" -ne 0 ] || fail 'reject_for_in_shrink: shrinking an iterated array was accepted'
[ "$(sed 's/\x1b\[[0-9;]*m//g' "$TMP_DIR/reject_for_in_shrink.log" | grep -c '^error\[')" -eq 1 ] &&
    grep -Fq 'error[E_BORROW_CONFLICT]' "$TMP_DIR/reject_for_in_shrink.log" &&
    grep -Fq 'reject_for_in_shrink.seen:9:9' "$TMP_DIR/reject_for_in_shrink.log" ||
    fail 'reject_for_in_shrink: expected exactly E_BORROW_CONFLICT at 9:9'
# Runtime-checked buffers: index and length.
expect_trap trap_byte_array_get 3 1 no
expect_trap trap_byte_array_set 3 1 no
expect_trap trap_int32_buffer_get 3 1 no
# Ranges taken by substring and slice.
expect_range_trap trap_substring 2 9 4
expect_range_trap trap_byte_array_slice 1 5 2

# The build carries the compiler-emitted guard and strict runtime accessors.
default_ir="$TMP_DIR/trap_array_int_read-fast-ir"
grep -rFq 'call void @seen_bounds_fail(' "$default_ir" ||
    fail 'build has no compiler-emitted bounds check'
grep -rFq 'call void @seen_bounds_strict_enable(' "$default_ir" ||
    fail 'build does not enable strict runtime accessors'

# In-range code is unaffected, with and without the still-accepted old flag.
build in_range
run in_range
[ "$RUN_STATUS" -eq 0 ] || fail "in-range program failed with checks (status $RUN_STATUS)"
expected=$(grep -F 'PASS: in-range' "$TMP_DIR/in_range-fast.log") ||
    fail 'in-range program printed no result'
build in_range@flag --bounds-check
run in_range@flag
[ "$RUN_STATUS" -eq 0 ] || fail 'in-range program failed with --bounds-check'
actual=$(grep -F 'PASS: in-range' "$TMP_DIR/in_range@flag-fast.log") ||
    fail 'in-range program printed no result with --bounds-check'
[ "$actual" = "$expected" ] || fail "in-range result changed with --bounds-check: $actual"
echo "$expected"
! grep -rFq 'call void @Array_set(' "$TMP_DIR/in_range-fast-ir" ||
    fail 'class element stores still go through Array_set'

# There is no build-wide opt-out.
status=0
run_compiler compile "$FIXTURES/in_range.seen" "$TMP_DIR/in_range-optout" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --frozen --fast \
    --no-bounds-check >"$TMP_DIR/optout.log" 2>&1 || status=$?
[ "$status" -ne 0 ] || fail '--no-bounds-check was accepted'

# The explicit unchecked form: raw element-pointer indexing inside unsafe.
build unsafe_raw_pointer
run unsafe_raw_pointer
[ "$RUN_STATUS" -eq 0 ] || fail "raw pointer fixture failed (status $RUN_STATUS)"
grep -Fq 'PASS: raw pointer sum=2016 checked=2016' "$TMP_DIR/unsafe_raw_pointer-fast.log" ||
    fail 'raw pointer fixture printed an unexpected result'
python3 - "$TMP_DIR/unsafe_raw_pointer-fast-ir" <<'PY' || fail 'raw pointer IR evidence'
import re
import sys
from pathlib import Path

functions = {}
for path in sorted(Path(sys.argv[1]).glob('*.ll')):
    for match in re.finditer(r'^define [^\n]+\n.*?^}', path.read_text(), re.MULTILINE | re.DOTALL):
        header = match[0].splitlines()[0]
        for name in ('rawSum', 'checkedSum'):
            if name in header:
                functions[name] = match[0]
if set(functions) != {'rawSum', 'checkedSum'}:
    raise SystemExit('missing fixture functions')
guard = 'call void @seen_bounds_fail('
if guard in functions['rawSum']:
    raise SystemExit('rawSum: raw pointer indexing carries a bounds check')
if guard not in functions['checkedSum']:
    raise SystemExit('checkedSum: array indexing lost its bounds check')
print('raw pointer indexing in unsafe is unchecked; array indexing beside it is checked')
PY

# Fixed-width, Bool and Char elements load and store inline, with checks.
build fixed_width_in_range
run fixed_width_in_range
[ "$RUN_STATUS" -eq 0 ] || fail "fixed-width program failed (status $RUN_STATUS)"
grep -F 'PASS: fixed-width total=30018605982' "$TMP_DIR/fixed_width_in_range-fast.log" ||
    fail 'fixed-width program printed an unexpected result'
! grep -rFq 'call ptr @seen_arr_get_element_ptr(' "$TMP_DIR/fixed_width_in_range-fast-ir" ||
    fail 'fixed-width reads still go through seen_arr_get_element_ptr'
! grep -rFq 'call void @Array_set(' "$TMP_DIR/fixed_width_in_range-fast-ir" ||
    fail 'fixed-width writes still go through Array_set'

build element_type_inference
run element_type_inference
[ "$RUN_STATUS" -eq 0 ] || fail "element type inference failed (status $RUN_STATUS)"
grep -F 'PASS: element type inference' "$TMP_DIR/element_type_inference-fast.log" ||
    fail 'element type inference printed no result'

build swap_element_kinds
run swap_element_kinds
[ "$RUN_STATUS" -eq 0 ] || fail "swap fixture failed (status $RUN_STATUS)"
grep -F 'PASS: swap element kinds' "$TMP_DIR/swap_element_kinds-fast.log" ||
    fail 'swap fixture printed no result'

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
        for name in ('provedSum', 'provedScale', 'shiftedSum', 'snapshotSum', 'growing', 'rangeDot'):
            if name in header:
                functions[name] = match[0]
missing = {'provedSum', 'provedScale', 'shiftedSum', 'snapshotSum', 'growing', 'rangeDot'} - set(functions)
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
for marker in ('; bounds-snapshot: a', '; bounds-snapshot: b'):
    if marker not in functions['snapshotSum']:
        raise SystemExit(f'snapshotSum: missing {marker}')
if functions['snapshotSum'].count(guard) != 3:
    raise SystemExit('snapshotSum: expected one check per access (3)')
loop_body = functions['snapshotSum'].split('bounds-snapshot: b', 1)[1]
if re.search(r'getelementptr inbounds %SeenArray, ptr %[0-9]+, i32 0, i32 [03]\n', loop_body):
    raise SystemExit('snapshotSum: loop body still reloads an array header')
if 'bounds-snapshot' in functions['growing'] or guard not in functions['growing']:
    raise SystemExit('growing: a resizing loop must not snapshot and must keep its check')
print('proved loops carry no bounds check; the shifted subscript keeps one')
if functions['rangeDot'].count('; bounds-range: k') != 1 or functions['rangeDot'].count('i1 false, i1') != 2:
    raise SystemExit('rangeDot: expected a range test and an unswitchable check for both accesses')
print('a non-resizing while loop checks against one snapshot length; a resizing loop reloads')
print('a counted loop tests its index range once; its checks become unswitchable')
PY

echo 'PASS: FEL-3115 out-of-range reads and writes trap, in-range code is unaffected, no build-wide opt-out exists and proved loops are unchecked'
