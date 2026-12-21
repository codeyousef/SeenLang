#!/usr/bin/env bash
# Source-level debugging (`seen compile ... --fast -g`): the program carries
# Seen DWARF that verifies, gdb stops on a Seen source line by file:line and
# by function name, reads parameters and locals (String, Int, Array<Int>)
# through tools/gdb/seen.py, and a backtrace names Seen functions and lines.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-debug-info-gdb

if ! command -v gdb >/dev/null 2>&1; then
    echo "FAIL: gdb is required for the source-level debugging regression" >&2
    exit 1
fi
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER_PREFIX=(bash "${SEEN_ATTESTED_COMPILER_RUNNER:?}")
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/seen-debug-info.XXXXXX")"
case "$TMP_DIR" in
    "$SEEN_ARTIFACT_ROOT"/seen-debug-info.*) ;;
    *) echo "Error: unsafe debug-info artifact path: $TMP_DIR" >&2; exit 1 ;;
esac
cleanup() {
    local status=$?
    if [ "$status" -ne 0 ] || [ -n "${SEEN_KEEP_TMP:-}" ]; then
        echo "Preserved debug-info artifacts: $TMP_DIR (status $status)" >&2
        exit "$status"
    fi
    [ -d "$TMP_DIR" ] && [ ! -L "$TMP_DIR" ] &&
        [ "$(dirname -- "$TMP_DIR")" = "$SEEN_ARTIFACT_ROOT" ] || exit 1
    rm -rf -- "$TMP_DIR"
}
trap cleanup EXIT

FIXTURE_DIR="$ROOT_DIR/tests/fixtures/debug-info"
SOURCE="$FIXTURE_DIR/debug_info_program.seen"
PRINTERS="$ROOT_DIR/tools/gdb/seen.py"
line_of() {
    local line
    line=$(grep -n "$1" "$SOURCE" | head -1 | cut -d: -f1)
    [ -n "$line" ] || { echo "FAIL: fixture marker $1 is missing" >&2; exit 1; }
    printf '%s\n' "$line"
}
DESCRIBE_LINE=$(line_of BREAK-DESCRIBE)
TOTAL_LINE=$(line_of BREAK-TOTAL)
INSPECT_LINE=$(line_of BREAK-INSPECT)

# 1. The debug IR verifies (DWARF records, a location on every instruction of
#    a described function) before any object is produced.
IR_DIR="$TMP_DIR/ir"
"${COMPILER_PREFIX[@]}" "$COMPILER" compile "$SOURCE" "$TMP_DIR/ir-only" \
    --fast -g --no-cache --emit-module-ir-dir "$IR_DIR" --stop-after-ir >"$TMP_DIR/ir.log" 2>&1 || {
    cat "$TMP_DIR/ir.log" >&2; echo "FAIL: debug IR emission failed" >&2; exit 1; }
"$ROOT_DIR/scripts/seen_ir_verify.sh" "$IR_DIR"/*.ll >"$TMP_DIR/verify.log" 2>&1 || {
    cat "$TMP_DIR/verify.log" >&2; echo "FAIL: debug IR does not verify" >&2; exit 1; }
grep -q 'distinct !DISubprogram(name: "describe"' "$IR_DIR"/*.ll || {
    echo "FAIL: describe has no DISubprogram" >&2; exit 1; }
grep -q '!DILocalVariable(name: "name", arg: 1' "$IR_DIR"/*.ll || {
    echo "FAIL: parameter name has no variable record" >&2; exit 1; }
grep -q '!llvm.dbg.cu' "$IR_DIR"/*.ll || { echo "FAIL: no compile unit" >&2; exit 1; }

# 2. The linked program runs unchanged and carries Seen line information.
PROGRAM="$TMP_DIR/debug_info_program"
"${COMPILER_PREFIX[@]}" "$COMPILER" compile "$SOURCE" "$PROGRAM" --fast -g \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/compile.log" 2>&1 || {
    cat "$TMP_DIR/compile.log" >&2; echo "FAIL: debug build failed" >&2; exit 1; }
expected_output=$'item seen\n43\n9\n14'
actual_output=$("$PROGRAM")
[ "$actual_output" = "$expected_output" ] || {
    printf 'FAIL: debug program output\nexpected:\n%s\nactual:\n%s\n' "$expected_output" "$actual_output" >&2
    exit 1; }

# 3. gdb stops at Seen lines and reads Seen values.
cat >"$TMP_DIR/session.gdb" <<EOF
set pagination off
set confirm off
source $PRINTERS
break debug_info_program.seen:$DESCRIBE_LINE
break total
break debug_info_program.seen:$INSPECT_LINE
run
echo ==DESCRIBE==\n
info args
print doubled
print label
backtrace 2
continue
echo ==TOTAL==\n
print values
info line *\$pc
continue
echo ==INSPECT==\n
info args
print corner
print points
print node->next
print node->next->name
continue
EOF
# The test scope allows 24 tasks: no DWARF indexing workers, no debuginfod,
# and the program started without a shell. gdb starts its (at most 8) workers
# before it reads -iex, and its Guile collector one marker thread per CPU
# unless GC_MARKERS says otherwise.
GC_MARKERS=1 gdb -q -batch -nx -iex "maint set worker-threads 0" -iex "set debuginfod enabled off" \
    -iex "set startup-with-shell off" -x "$TMP_DIR/session.gdb" "$PROGRAM" >"$TMP_DIR/gdb.log" 2>&1 || true

expect() {
    grep -qE -- "$1" "$TMP_DIR/gdb.log" || {
        cat "$TMP_DIR/gdb.log" >&2
        echo "FAIL: gdb output lacks: $2" >&2
        exit 1
    }
}
expect "Breakpoint 1 at .*: file .*debug_info_program\\.seen, line $DESCRIBE_LINE\\." "file:line breakpoint resolves to the Seen line"
expect "Breakpoint 2 at .*: file .*debug_info_program\\.seen, line" "function breakpoint resolves to a Seen line"
expect "^name = \"seen\"" "String parameter value"
expect "^count = 21" "Int parameter value"
expect "= 42" "Int local value"
expect "= \"item seen\"" "String local value"
expect "#0 +describe .*debug_info_program\\.seen:$DESCRIBE_LINE" "backtrace frame with Seen file and line"
expect "#1 +.* main .*debug_info_program\\.seen:[0-9]+" "caller frame with Seen file and line"
expect "Array<Int> of length 2 = \\{4, 5\\}" "Array<Int> value"
expect "Line [0-9]+ of \".*debug_info_program\\.seen\"" "line table for total"

# Objects show their fields, nullables their value or null, and nothing prints
# an address as if it were a number.
expect '^node = Node@0x[0-9a-f]+ = \{id = 7, name = "a root with a long name", next = Node@0x[0-9a-f]+, flag = true, small = 9 .*at = \{x = 1, y = 2\.5\}, tags = Array<String> of length 2 = \{"red", "blue"\}, ratio = 1\.5\}' "class fields"
expect '^rest = Node \(null\)' "null class reference"
expect '^width = 42' "Int? value"
expect '^title = "hi"' "String? value"
expect '^place = Point@0x[0-9a-f]+ = \{x = 8, y = 9\.5\}' "data struct? value"
expect '^missing = null' "null Bool?"
expect '^box = Box<Int>@0x[0-9a-f]+ = \{item = 3, count = 4\}' "generic class fields"
expect '^change = fn\(Int\) -> Int .+' "function value"
expect '^color = Green' "enum value"
expect '= \{x = 3, y = 4\.5\}' "data struct local"
expect 'Array<Point> of length 2 = \{\{x = 3, y = 4\.5\}, \{x = 5, y = 6\.5\}\}' "array of data structs"
expect '= Node@0x[0-9a-f]+ = \{id = 8, name = "tail", next = Node \(null\)' "object behind a reference"
expect '= "tail"$' "field of an object behind a reference"

echo "PASS: Seen source-level debugging with gdb"
