#!/usr/bin/env bash
# Link runtime ABI contract (work item R1): seen_link.c on its own and region
# routing through the whole runtime, each under AddressSanitizer and
# UndefinedBehaviorSanitizer, plus an informational micro-benchmark.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-link-runtime-abi

if [ "${SEEN_CAPPED_PLATFORM_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" --platform "$SCOPE" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-platform-active "$SCOPE"
[ "${SEEN_LOW_MEMORY:-0}" = 1 ] && [ "${SEEN_JOBS:-0}" = 1 ] &&
    [ "${SEEN_OPT_JOBS:-0}" = 1 ] || {
    echo "FAIL: link runtime ABI contract requires serial low-memory settings" >&2
    exit 126
}

WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/link-abi.XXXXXX")"
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$WORK_DIR" in
            "$SEEN_ARTIFACT_ROOT"/link-abi.*)
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
                ;;
            *) status=1 ;;
        esac
    else
        echo "Preserved link ABI artifacts: $WORK_DIR" >&2
    fi
    exit "$status"
}
trap cleanup EXIT

RUNTIME_DIR="$ROOT_DIR/seen_runtime"
TEST_DIR="$ROOT_DIR/tests/compiler_regressions"

run_probe() {
    local label=$1 sanitizer=$2
    if [ "$sanitizer" = address ]; then
        bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
            --compile-log "$WORK_DIR/$label.compile.log" -- "$WORK_DIR/$label"
    else
        timeout --foreground --kill-after=5s 300s "$WORK_DIR/$label"
    fi
}

# 1. seen_link.c on its own: links, pins, retirement, routing core.
link_probe() {
    local sanitizer=$1 label="link-$1"
    (
        set -x
        clang -std=c11 -O1 -g -Wall -Wextra -Werror -pthread \
            -fsanitize="$sanitizer" -fno-sanitize-recover=all \
            -I "$RUNTIME_DIR" "$TEST_DIR/seen_link_contract.c" \
            "$RUNTIME_DIR/seen_link.c" -o "$WORK_DIR/$label"
    ) >"$WORK_DIR/$label.compile.log" 2>&1
    run_probe "$label" "$sanitizer"
}

# 2. Whole runtime: routing of pool/malloc/arrays/strings, bulk release,
#    region-aware release, stale region handles.
routing_probe() {
    local sanitizer=$1 label="routing-$1"
    (
        set -x
        clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -pthread \
            -fsanitize="$sanitizer" -fno-sanitize-recover=all \
            -I "$RUNTIME_DIR" -c "$TEST_DIR/seen_region_routing_contract.c" \
            -o "$WORK_DIR/$label.o"
        clang -O1 -g -pthread -fsanitize="$sanitizer" -fno-sanitize-recover=all \
            -I "$RUNTIME_DIR" "$WORK_DIR/$label.o" \
            "$RUNTIME_DIR/seen_runtime.c" "$RUNTIME_DIR/seen_region.c" \
            -o "$WORK_DIR/$label" -lm -ldl
    ) >"$WORK_DIR/$label.compile.log" 2>&1
    run_probe "$label" "$sanitizer"
}

for sanitizer in undefined address; do
    link_probe "$sanitizer"
    routing_probe "$sanitizer"
done

# 3. Micro-benchmark: reported, never gated (timings vary by host).
clang -O3 -pthread -I "$RUNTIME_DIR" "$TEST_DIR/seen_link_bench.c" \
    "$RUNTIME_DIR/seen_runtime.c" "$RUNTIME_DIR/seen_region.c" \
    -o "$WORK_DIR/bench" -lm -ldl >"$WORK_DIR/bench.compile.log" 2>&1
timeout --foreground --kill-after=5s 300s "$WORK_DIR/bench"
clang -O3 -pthread -I "$RUNTIME_DIR" "$TEST_DIR/seen_link_chase_bench.c" \
    "$RUNTIME_DIR/seen_runtime.c" "$RUNTIME_DIR/seen_region.c" \
    -o "$WORK_DIR/chase" -lm -ldl >"$WORK_DIR/chase.compile.log" 2>&1
timeout --foreground --kill-after=5s 300s "$WORK_DIR/chase"

if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -Werror \
        -I "$RUNTIME_DIR" -c "$RUNTIME_DIR/seen_link.c" \
        -o "$WORK_DIR/link-windows.o"
fi

echo "PASS: link runtime ABI contract (FEL-3126, FEL-3120)"
