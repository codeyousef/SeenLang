#!/usr/bin/env bash
# Manual link-runtime micro-benchmarks (seen_link_bench.c and
# seen_link_chase_bench.c). Timings are informational and never gated, because
# they vary by host. CI does not run this script; the correctness contract is
# seen_link_runtime_abi.sh.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-link-bench-manual

if [ "${SEEN_CAPPED_PLATFORM_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" --platform "$SCOPE" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-platform-active "$SCOPE"

WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/link-bench.XXXXXX")"
cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/link-bench.*)
            [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] && rm -rf -- "$WORK_DIR"
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

RUNTIME_DIR="$ROOT_DIR/seen_runtime"
TEST_DIR="$ROOT_DIR/tests/compiler_regressions"

for bench in seen_link_bench seen_link_chase_bench; do
    clang -O3 -pthread -I "$RUNTIME_DIR" "$TEST_DIR/$bench.c" \
        "$RUNTIME_DIR/seen_runtime.c" "$RUNTIME_DIR/seen_region.c" \
        -o "$WORK_DIR/$bench" -lm -ldl >"$WORK_DIR/$bench.compile.log" 2>&1
    timeout --foreground --kill-after=5s 300s "$WORK_DIR/$bench"
done
