#!/usr/bin/env bash
# 0.24 WP-7: a nullable concrete class `C?` is the class handle itself, 0 for
# null. The fixture drives fields, locals, arguments, results, `?:`, `?.`,
# native map/list lookups and removals through the niche word for 20 rounds
# and requires every node dropped exactly once with no bytes left behind.
# The IR check proves the representation: a `C?` result is an i64 word and
# building one allocates no 24-byte Option box.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-wp7-niche-nullable

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER_PREFIX=(bash "${SEEN_ATTESTED_COMPILER_RUNNER:?}")
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/seen-wp7-niche.XXXXXX")"
case "$TMP_DIR" in
    "$SEEN_ARTIFACT_ROOT"/seen-wp7-niche.*) ;;
    *) echo "Error: unsafe WP-7 artifact path: $TMP_DIR" >&2; exit 1 ;;
esac
cleanup() {
    local status=$?
    if [ "$status" -ne 0 ] || [ -n "${SEEN_KEEP_TMP:-}" ]; then
        echo "Preserved WP-7 artifacts: $TMP_DIR (status $status)" >&2
        exit "$status"
    fi
    [ -d "$TMP_DIR" ] && [ ! -L "$TMP_DIR" ] &&
        [ "$(dirname -- "$TMP_DIR")" = "$SEEN_ARTIFACT_ROOT" ] || exit 1
    rm -rf -- "$TMP_DIR"
}
trap cleanup EXIT

SOURCE="$ROOT_DIR/tests/fixtures/wp7-niche-nullable/main.seen"
EXPECTED="PASS: a nullable class is its handle with 0 for null"

# 1. Representation: a `TreeNode?` parameter is a handle word, and storing
#    class values into `TreeNode?` fields (build) allocates no Option box
#    (seen_pool_alloc(i64 24)).
IR_DIR="$TMP_DIR/ir"
"${COMPILER_PREFIX[@]}" "$COMPILER" compile "$SOURCE" "$TMP_DIR/ir-only" \
    --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    --emit-module-ir-dir "$IR_DIR" --stop-after-ir >"$TMP_DIR/ir.log" 2>&1 || {
    cat "$TMP_DIR/ir.log" >&2; echo "FAIL: WP-7 IR emission failed" >&2; exit 1; }
"$ROOT_DIR/scripts/seen_ir_verify.sh" "$IR_DIR"/*.ll >"$TMP_DIR/verify.log" 2>&1 || {
    cat "$TMP_DIR/verify.log" >&2; echo "FAIL: WP-7 IR does not verify" >&2; exit 1; }
grep -q '^define [^@]*@count(i64 ' "$IR_DIR"/*.ll || {
    grep '@count(' "$IR_DIR"/*.ll >&2; echo "FAIL: a TreeNode? parameter is not a handle word" >&2; exit 1; }
awk '/^define .*@build\(/,/^}/' "$IR_DIR"/*.ll >"$TMP_DIR/build.ll"
[ -s "$TMP_DIR/build.ll" ] || { echo "FAIL: build() is missing from the IR" >&2; exit 1; }
if grep -q 'seen_pool_alloc(i64 24)' "$TMP_DIR/build.ll"; then
    cat "$TMP_DIR/build.ll" >&2
    echo "FAIL: storing a TreeNode? field allocated an Option box" >&2
    exit 1
fi
echo "PASS: TreeNode? parameters and fields are handle words with no Option box"

# 2. Behaviour and exact ownership in fast and release builds.
for mode in fast release; do
    "${COMPILER_PREFIX[@]}" "$COMPILER" compile "$SOURCE" "$TMP_DIR/wp7-$mode" \
        "--$mode" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/$mode.log" 2>&1 || {
        tail -c 32768 "$TMP_DIR/$mode.log" >&2; echo "FAIL: WP-7 fixture ($mode) did not compile" >&2; exit 1; }
    output="$(timeout --foreground --kill-after=5s 120s "$TMP_DIR/wp7-$mode" 2>&1)" || {
        printf '%s\n' "$output" >&2; echo "FAIL: WP-7 fixture ($mode) exited non-zero" >&2; exit 1; }
    printf '%s\n' "$output" | grep -Fxq "$EXPECTED" || {
        printf '%s\n' "$output" >&2; echo "FAIL: WP-7 fixture ($mode) did not report: $EXPECTED" >&2; exit 1; }
    echo "PASS: WP-7 niche nullable rounds ($mode)"
    "${COMPILER_PREFIX[@]}" "$COMPILER" compile "$ROOT_DIR/tests/fixtures/wp7-niche-nullable/global_exit.seen" \
        "$TMP_DIR/global-$mode" "--$mode" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/global-$mode.log" 2>&1 || {
        tail -c 32768 "$TMP_DIR/global-$mode.log" >&2; echo "FAIL: WP-7 global fixture ($mode) did not compile" >&2; exit 1; }
    output="$(timeout --foreground --kill-after=5s 60s "$TMP_DIR/global-$mode" 2>&1)" || {
        printf '%s\n' "$output" >&2; echo "FAIL: WP-7 global fixture ($mode) exited non-zero" >&2; exit 1; }
    [ "$output" = $'drop 1\nend\ndrop 2' ] || {
        printf '%s\n' "$output" >&2; echo "FAIL: a nullable class global ($mode) was not dropped at exit" >&2; exit 1; }
    echo "PASS: WP-7 nullable class global is dropped at exit ($mode)"
done
echo "PASS: 0.24 WP-7 null-pointer niche for nullable classes"
