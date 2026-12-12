#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-json-large-object-release
RELEASE_TARGET_CPU=x86-64

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ] &&
   [ "${SEEN_MEMORY_GUARD_IN_SCOPE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" = 1 ]; then
    bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
    COMPILER_PREFIX=(bash "${SEEN_ATTESTED_COMPILER_RUNNER:?}")
else
    "$ROOT_DIR/scripts/run_in_hard_memory_scope.sh" --verify-only
    COMPILER_PREFIX=()
fi
seen_cache_args_for_compiler "$COMPILER"

WORK_DIR="$(mktemp -d "${SEEN_ARTIFACT_ROOT:?}/json-large-object.XXXXXX")"
cleanup() { rm -rf -- "$WORK_DIR"; }
trap cleanup EXIT

awk 'BEGIN {
    printf "{"
    for (i = 0; i < 248044; i++) {
        if (i > 0) printf ","
        if (i % 3 == 0) printf "\"token_%d_العربية\":%d", i, i
        else if (i % 3 == 1) printf "\"token_%d_中文\":%d", i, i
        else printf "\"token_%d_🙂\":%d", i, i
    }
    printf "}\n"
}' > "$WORK_DIR/object.json"

timeout --foreground --kill-after=10s 900s \
    "${COMPILER_PREFIX[@]}" "$COMPILER" compile \
    "$ROOT_DIR/seen_std/tests/json/large_object_release_fixture.seen" \
    "$WORK_DIR/large-object" --release --lto thin ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork \
    --target-cpu "$RELEASE_TARGET_CPU"
timeout --foreground --kill-after=5s 300s \
    bash -c 'ulimit -S -s 8192; exec "$1" "$2"' _ \
    "$WORK_DIR/large-object" "$WORK_DIR/object.json"

ASAN_COMPILE_LOG="$WORK_DIR/bool-assignment-sanitizer.compile.log"
if ! timeout --foreground --kill-after=10s 600s \
    "${COMPILER_PREFIX[@]}" "$COMPILER" compile \
    "$ROOT_DIR/seen_std/tests/array_bool_assignment_sanitizer.seen" \
    "$WORK_DIR/bool-assignment-sanitizer" --fast --sanitize=address \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork --target-cpu "$RELEASE_TARGET_CPU" \
    >"$ASAN_COMPILE_LOG" 2>&1; then

    tail -c 32768 "$ASAN_COMPILE_LOG" >&2
    exit 1
fi
ASAN_COMMAND=(bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
    --compile-log "$ASAN_COMPILE_LOG" -- \
    "$WORK_DIR/bool-assignment-sanitizer")
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" = 1 ]; then
    timeout --foreground --kill-after=5s 300s "${ASAN_COMMAND[@]}"
else
    timeout --foreground --kill-after=5s 300s \
        bash "$CAPPED_ENTRY" "$SCOPE-asan" --compiler "$COMPILER" -- \
        "${ASAN_COMMAND[@]}"
fi

# The release crash above was a key count keyAt handed out without a copy.
KEY_COMPILE_LOG="$WORK_DIR/object-key-sanitizer.compile.log"
if ! timeout --foreground --kill-after=10s 600s \
    "${COMPILER_PREFIX[@]}" "$COMPILER" compile \
    "$ROOT_DIR/seen_std/tests/json/object_key_copy_sanitizer.seen" \
    "$WORK_DIR/object-key-sanitizer" --fast --sanitize=address \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork --target-cpu "$RELEASE_TARGET_CPU" \
    >"$KEY_COMPILE_LOG" 2>&1; then

    tail -c 32768 "$KEY_COMPILE_LOG" >&2
    exit 1
fi
KEY_COMMAND=(bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
    --compile-log "$KEY_COMPILE_LOG" -- \
    "$WORK_DIR/object-key-sanitizer")
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" = 1 ]; then
    timeout --foreground --kill-after=5s 300s "${KEY_COMMAND[@]}" >"$WORK_DIR/object-key.log"
else
    timeout --foreground --kill-after=5s 300s \
        bash "$CAPPED_ENTRY" "$SCOPE-asan" --compiler "$COMPILER" -- \
        "${KEY_COMMAND[@]}" >"$WORK_DIR/object-key.log"
fi
grep -Fxq 'PASS: JSON object keys copied out of keyAt' "$WORK_DIR/object-key.log"
