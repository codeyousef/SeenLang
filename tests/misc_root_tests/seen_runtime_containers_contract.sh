#!/usr/bin/env bash
# Runtime containers contract: the contiguous StringBuilder, HashMap removal
# without tombstones and the slab pool that returns memory, built against the
# whole runtime under AddressSanitizer and UndefinedBehaviorSanitizer.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-runtime-containers

if [ "${SEEN_CAPPED_PLATFORM_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" --platform "$SCOPE" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-platform-active "$SCOPE"
[ "${SEEN_LOW_MEMORY:-0}" = 1 ] && [ "${SEEN_JOBS:-0}" = 1 ] &&
    [ "${SEEN_OPT_JOBS:-0}" = 1 ] || {
    echo "FAIL: runtime containers contract requires serial low-memory settings" >&2
    exit 126
}

WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/runtime-containers.XXXXXX")"
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$WORK_DIR" in
            "$SEEN_ARTIFACT_ROOT"/runtime-containers.*)
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
                ;;
            *) status=1 ;;
        esac
    else
        echo "Preserved runtime containers artifacts: $WORK_DIR" >&2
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
            --compile-log "$WORK_DIR/$label.compile.log" -- \
            "$WORK_DIR/$label" "$WORK_DIR"
    else
        timeout --foreground --kill-after=5s 600s "$WORK_DIR/$label" "$WORK_DIR"
    fi
}

containers_probe() {
    local sanitizer=$1 label="containers-$1"
    (
        set -x
        clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -pthread \
            -fsanitize="$sanitizer" -fno-sanitize-recover=all \
            -I "$RUNTIME_DIR" -c "$TEST_DIR/seen_runtime_containers_contract.c" \
            -o "$WORK_DIR/$label.o" &&
        clang -O1 -g -pthread -fsanitize="$sanitizer" -fno-sanitize-recover=all \
            -I "$RUNTIME_DIR" "$WORK_DIR/$label.o" \
            "$RUNTIME_DIR/seen_runtime.c" "$RUNTIME_DIR/seen_region.c" \
            -o "$WORK_DIR/$label" -lm -ldl
    ) >"$WORK_DIR/$label.compile.log" 2>&1 || {
        cat "$WORK_DIR/$label.compile.log" >&2
        exit 1
    }
    run_probe "$label" "$sanitizer"
}

for sanitizer in undefined address; do
    containers_probe "$sanitizer"
done

echo "PASS: runtime containers contract (FEL-3123)"
