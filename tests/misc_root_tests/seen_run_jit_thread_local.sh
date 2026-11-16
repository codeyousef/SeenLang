#!/usr/bin/env bash
# `seen run` (the JIT path, not --aot) runs programs whose runtime and code
# keep thread-local state: hello, and a module-level mutable global written
# from two worker threads, where each thread must see its own copy. Guards
# the JIT runtime against TLS relocations the JIT linker cannot apply.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-run-jit-thread-local
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
FIXTURES="$ROOT_DIR/tests/fixtures/jit-run"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/seen-run-jit.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/seen-run-jit.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] && rm -rf -- "$WORK_DIR"
            else
                echo "Preserved seen run JIT artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

command -v lli >/dev/null || { echo "FAIL: lli is required for seen run" >&2; exit 1; }

for entry in "run_hello|PASS: seen run hello" \
    "thread_local_global|PASS: seen run keeps one copy of a mutable global per thread"; do
    name=${entry%%|*}
    expected=${entry#*|}
    cp "$FIXTURES/$name.seen" "$WORK_DIR/$name.seen"
    log="$WORK_DIR/$name.log"
    status=0
    (cd "$WORK_DIR" && timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" run "$name.seen") >"$log" 2>&1 || status=$?
    if [ "$status" -ne 0 ]; then
        tail -n 40 "$log" >&2
        echo "FAIL: seen run $name exited with status $status" >&2
        exit 1
    fi
    # The JIT path itself must run the program: no silent AOT fallback.
    if grep -Eq 'falling back to AOT|JIT session error|Failed to materialize' "$log"; then
        tail -n 40 "$log" >&2
        echo "FAIL: seen run $name did not execute through the JIT" >&2
        exit 1
    fi
    if grep -Fq 'SHARED:' "$log"; then
        tail -n 40 "$log" >&2
        echo "FAIL: seen run $name shared a thread-local global" >&2
        exit 1
    fi
    grep -Fxq "$expected" "$log" || {
        tail -n 40 "$log" >&2
        echo "FAIL: seen run $name did not print: $expected" >&2
        exit 1
    }
done

echo 'PASS: seen run executes hello and per-thread mutable globals through the JIT'
