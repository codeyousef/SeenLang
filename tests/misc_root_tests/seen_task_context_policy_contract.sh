#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-task-context-policy
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/task-context-policy.XXXXXX")"
source "$ROOT_DIR/scripts/report_fixture_failure_logs.sh"
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$TMP_DIR" in
            "$SEEN_ARTIFACT_ROOT"/task-context-policy.*) rm -rf -- "$TMP_DIR" ;;
            *) status=1 ;;
        esac
    else
        echo "Preserved executor artifacts: $TMP_DIR" >&2
        seen_report_fixture_failure_logs "$TMP_DIR"
    fi
    exit "$status"
}
trap cleanup EXIT

POLICY_COMPILE_FLAGS=()
compile_case() {
    local profile=$1
    local name=$2
    local source=$3
    local expected_status=${4:-0}
    local flags=(--fast)
    if [ "$profile" = release ]; then flags=(--release --lto=thin); fi
    local log="$TMP_DIR/$name-$profile.log"
    bash "$ATTESTED_SEEN" "$COMPILER" compile \
        "$source" "$TMP_DIR/$name-$profile" \
        ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --frozen --target-cpu=x86-64 \
        "${flags[@]}" "${POLICY_COMPILE_FLAGS[@]}" >"$log" 2>&1
    local status=0
    if (ulimit -c 0; timeout --foreground --kill-after=5s 120s "$TMP_DIR/$name-$profile") >>"$log" 2>&1; then
        status=0
    else
        status=$?
    fi
    if [ "$status" -ne "$expected_status" ]; then
        echo "FAIL: $name-$profile exited $status, expected $expected_status" >&2
        return 1
    fi
}

for profile in fast release; do
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" lifecycle "$ROOT_DIR/seen_std/tests/async/async-002f.seen"
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" adverse "$ROOT_DIR/seen_std/tests/async/async-002f-adverse.seen"
    compile_case "$profile" unhandled-panic "$ROOT_DIR/tests/fixtures/async/unhandled_task_panic.seen" 134
    rg -Fq "PANIC:" "$TMP_DIR/unhandled-panic-$profile.log"
done

POLICY_COMPILE_FLAGS=(--coverage)
for name in lifecycle adverse; do
    source="$ROOT_DIR/seen_std/tests/async/async-002f.seen"
    if [ "$name" = adverse ]; then source="$ROOT_DIR/seen_std/tests/async/async-002f-adverse.seen"; fi
    export LLVM_PROFILE_FILE="$TMP_DIR/$name.profraw"
    if [ "$name" = adverse ]; then
        SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case fast "coverage-$name" "$source"
    else
        compile_case fast "coverage-$name" "$source"
    fi
done
source "$ROOT_DIR/scripts/source_coverage_fixture_support.sh"
seen_verify_source_coverage "$TMP_DIR/policy" \
    --fixture "$TMP_DIR/coverage-lifecycle-fast" "$TMP_DIR/lifecycle.profraw" \
    --fixture "$TMP_DIR/coverage-adverse-fast" "$TMP_DIR/adverse.profraw" \
    --source seen_std/src/async/task_diagnostics.seen \
    --source seen_std/src/async/owned_strings.seen \
    --source seen_std/src/async/join_report.seen

if bash "$ATTESTED_SEEN" "$COMPILER" check \
    "$ROOT_DIR/tests/fixtures/async/escaping_task_context.seen" >"$TMP_DIR/unsafe.log" 2>&1; then
    echo "FAIL: executor admitted an escaping borrowed task context" >&2
    exit 1
fi
rg -Fq E_TYPE_BOUND "$TMP_DIR/unsafe.log"
echo "PASS: task capture, typed panic, progress and fallback policy in fast and release/ThinLTO"
