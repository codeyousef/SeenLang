#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-multithread-executor
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/multithread-executor.XXXXXX")"
source "$ROOT_DIR/scripts/report_fixture_failure_logs.sh"
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$TMP_DIR" in
            "$SEEN_ARTIFACT_ROOT"/multithread-executor.*) rm -rf -- "$TMP_DIR" ;;
            *) status=1 ;;
        esac
    else
        echo "Preserved executor artifacts: $TMP_DIR" >&2
        seen_report_fixture_failure_logs "$TMP_DIR"
    fi
    exit "$status"
}
trap cleanup EXIT

EXECUTOR_COMPILE_FLAGS=()
compile_case() {
    local profile=$1
    local name=$2
    local source=$3
    local flags=(--fast)
    if [ "$profile" = release ]; then flags=(--release --lto=thin); fi
    if [ "$profile" = undefined ] || [ "$profile" = address ]; then flags+=("--sanitize=$profile"); fi
    local log="$TMP_DIR/$name-$profile.log"
    bash "$ATTESTED_SEEN" "$COMPILER" compile \
        "$source" "$TMP_DIR/$name-$profile" \
        --no-cache --frozen --target-cpu=x86-64 --emit-module-ir-dir "$TMP_DIR/$name-$profile-ir" \
        "${flags[@]}" "${EXECUTOR_COMPILE_FLAGS[@]}" >"$log" 2>&1
    if [ "$profile" = address ]; then
        timeout --foreground --kill-after=5s 120s bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
            --target-root "$TMP_DIR" --compile-log "$log" -- "$TMP_DIR/$name-$profile" >>"$log" 2>&1
    else
        UBSAN_OPTIONS=abort_on_error=1:halt_on_error=1:print_stacktrace=0 \
            timeout --foreground --kill-after=5s 120s "$TMP_DIR/$name-$profile" >>"$log" 2>&1
    fi
    local dispatch_status=0
    rg -n '@"?T_(run|release|onEvent)"?\(' "$TMP_DIR/$name-$profile-ir"/seen_module_*.ll >>"$log" || dispatch_status=$?
    if [ "$dispatch_status" -ne 1 ]; then
        echo 'FAIL: unresolved generic callback dispatch or unreadable emitted LLVM' >&2
        exit 1
    fi
}

for profile in fast release; do
    compile_case "$profile" trait-registry "$ROOT_DIR/tests/compiler_regressions/trait_registry_identity.seen"
    compile_case "$profile" fixed-width-array "$ROOT_DIR/tests/compiler_regressions/fixed_width_array_fill.seen"
    compile_case "$profile" boolean-array "$ROOT_DIR/tests/compiler_regressions/boolean_array_literals.seen"
    compile_case "$profile" pointer-index "$ROOT_DIR/tests/compiler_regressions/typed_pointer_index.seen"
    compile_case "$profile" trait-scalars "$ROOT_DIR/tests/compiler_regressions/dyn_fixed_width_returns.seen"
    compile_case "$profile" trait-methods "$ROOT_DIR/tests/compiler_regressions/dyn_method_arguments.seen"
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" trait-fields "$ROOT_DIR/tests/compiler_regressions/impl_field_method_receivers.seen"
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" generic-array "$ROOT_DIR/tests/fixtures/async/generic_array_field_cleanup.seen"
    compile_case "$profile" generic-field-type "$ROOT_DIR/compiler_seen/tests/generic_field_type.seen"
    compile_case "$profile" generic-result-inference "$ROOT_DIR/tests/fixtures/async/generic_result_inference.seen"
    compile_case "$profile" generic-call-plan "$ROOT_DIR/compiler_seen/tests/generic_call_type.seen"
    compile_case "$profile" capability-snapshots "$ROOT_DIR/compiler_seen/tests/capability_snapshots.seen"
    compile_case "$profile" generic-send "$ROOT_DIR/tests/fixtures/async/generic_send_registry.seen"
    compile_case "$profile" generic-call-ownership "$ROOT_DIR/tests/fixtures/async/generic_call_ownership.seen"
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" move-witness "$ROOT_DIR/tests/fixtures/async/move_job_witness.seen"
    compile_case "$profile" pool-release "$ROOT_DIR/tests/fixtures/async/pool_release_pointer_abi.seen"
    compile_case "$profile" shared-sync "$ROOT_DIR/tests/fixtures/async/shared_sync_state.seen"
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" lifecycle "$ROOT_DIR/seen_std/tests/async/async-002a.seen"
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" adverse "$ROOT_DIR/seen_std/tests/async/async-002a-adverse.seen"
    compile_case "$profile" imported "$ROOT_DIR/tests/fixtures/async/cross_module.seen"
done
rg -Fq 'PASS: trait registration identity deduplicates scans and preserves declared slots' "$TMP_DIR/trait-registry-fast.log"

# Compiler regressions with ownership or bounds behaviour also run under
# UBSan and ASan. This script is their only home.
for profile in undefined address; do
    compile_case "$profile" fixed-width-array "$ROOT_DIR/tests/compiler_regressions/fixed_width_array_fill.seen"
    compile_case "$profile" boolean-array "$ROOT_DIR/tests/compiler_regressions/boolean_array_literals.seen"
    compile_case "$profile" pointer-index "$ROOT_DIR/tests/compiler_regressions/typed_pointer_index.seen"
    compile_case "$profile" trait-scalars "$ROOT_DIR/tests/compiler_regressions/dyn_fixed_width_returns.seen"
    compile_case "$profile" trait-methods "$ROOT_DIR/tests/compiler_regressions/dyn_method_arguments.seen"
done
for profile in fast release undefined address; do
    rg -Fq 'PASS: Boolean array literals preserve values evaluation and ownership' "$TMP_DIR/boolean-array-$profile.log"
    rg -Fq 'PASS: static instance and forwarded trait arguments preserve identity and box ownership' "$TMP_DIR/trait-methods-$profile.log"
done
for invalid in negative overflow; do
    status=0
    timeout --foreground --kill-after=5s 30s "$TMP_DIR/fixed-width-array-fast" "$invalid" > "$TMP_DIR/fixed-width-array-$invalid.log" 2>&1 || status=$?
    if [ "$status" -eq 0 ]; then echo "FAIL: invalid filled array length accepted: $invalid" >&2; exit 1; fi
    case "$status" in 124|125|126|127|137|143) exit "$status" ;; esac
    rg -Fq 'PANIC: index out of bounds:' "$TMP_DIR/fixed-width-array-$invalid.log"
done


# Include scheduler clients: synchronization owners and nested joins exercise
# the same executor implementation, so their profiles belong to this scope.
EXECUTOR_COMPILE_FLAGS=(--coverage)
coverage_sources=(async-002a async-002a-adverse async-002b async-002b-adverse async-002c async-002f async-002g)
coverage_arguments=()
for name in "${coverage_sources[@]}"; do
    export LLVM_PROFILE_FILE="$TMP_DIR/$name.profraw"
    case "$name" in
        async-002a|async-002a-adverse|async-002b|async-002b-adverse|async-002c|async-002g)
            SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case fast "coverage-$name" "$ROOT_DIR/seen_std/tests/async/$name.seen"
            ;;
        *)
            compile_case fast "coverage-$name" "$ROOT_DIR/seen_std/tests/async/$name.seen"
            ;;
    esac
    coverage_arguments+=(--fixture "$TMP_DIR/coverage-$name-fast" "$TMP_DIR/$name.profraw")
done
export LLVM_PROFILE_FILE="$TMP_DIR/move-witness.profraw"
SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case fast coverage-move-witness "$ROOT_DIR/tests/fixtures/async/move_job_witness.seen"
coverage_arguments+=(--fixture "$TMP_DIR/coverage-move-witness-fast" "$TMP_DIR/move-witness.profraw")
source "$ROOT_DIR/scripts/source_coverage_fixture_support.sh"
# Native failure recovery: each run fails one native call (sync_abi.c
# SEEN_TEST_SYNC_FAULT). Every outcome must be completed work or an AsyncError
# with no leaked thread, mutex or condition; the merged profile joins the scope.
export LLVM_PROFILE_FILE="$TMP_DIR/native-faults-base.profraw"
SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case fast coverage-native-faults "$ROOT_DIR/tests/fixtures/async/executor_native_faults.seen"
fault_profiles=("$TMP_DIR/native-faults-base.profraw")
fault_sites=()
for site in mutex_create condition_create thread_create thread_join; do
    fault_sites+=("$site:1" "$site:2" "$site:3")
done
for n in $(seq 1 160); do fault_sites+=("mutex_lock:$n"); done
for n in $(seq 1 250); do fault_sites+=("lease_lock:$n"); done
for workers in 1 2; do
    for fault in "${fault_sites[@]}"; do
        profile="$TMP_DIR/native-faults-$workers-${fault/:/-}.profraw"
        log="$TMP_DIR/native-faults-$workers-${fault/:/-}.log"
        if ! LLVM_PROFILE_FILE="$profile" SEEN_TEST_SYNC_FAULT="$fault" \
            timeout --foreground --kill-after=5s 60s "$TMP_DIR/coverage-native-faults-fast" "$workers" >"$log" 2>&1 ||
            ! rg -Fxq "PASS: executor native fault $fault" "$log"; then
            echo "FAIL: executor with $workers worker(s) did not recover from native fault $fault" >&2
            tail -n 20 "$log" >&2
            exit 1
        fi
        fault_profiles+=("$profile")
    done
done
seen_source_coverage_tool llvm-profdata merge -sparse --num-threads=1 \
    "${fault_profiles[@]}" -o "$TMP_DIR/native-faults.profdata"
coverage_arguments+=(--fixture "$TMP_DIR/coverage-native-faults-fast" "$TMP_DIR/native-faults.profdata")
seen_verify_source_coverage "$TMP_DIR/executor" "${coverage_arguments[@]}" \
    --source seen_std/src/async/executor_core.seen --source seen_std/src/async/multithread.seen


check_rejection() {
    local name=$1 source=$2 expected=$3
    local log="$TMP_DIR/$name.log"
    if env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" check "$source" >"$log" 2>&1; then
        echo "FAIL: executor accepted negative fixture $name" >&2
        exit 1
    fi
    rg -Fq "$expected" "$log"
    if rg -q 'error\[E_(TYPE|BINDING)_UNKNOWN\]' "$log"; then
        echo "FAIL: negative fixture $name contains unresolved types or bindings" >&2
        exit 1
    fi
}

check_rejection unsafe "$ROOT_DIR/tests/fixtures/async/unsafe_job.seen" E_TYPE_BOUND
check_rejection generic-move "$ROOT_DIR/tests/fixtures/async/generic_move_rejected.seen" E_OWNERSHIP_USE_AFTER_MOVE
check_rejection move-witness "$ROOT_DIR/tests/fixtures/async/move_job_after_move.seen" E_OWNERSHIP_USE_AFTER_MOVE
check_rejection unsafe-owned "$ROOT_DIR/tests/fixtures/async/unsafe_owned_job.seen" E_TYPE_BOUND
check_rejection unsafe-execution "$ROOT_DIR/tests/fixtures/async/unsafe_executor_execution.seen" E_UNSAFE_REQUIRED

# A condition wait releases the mutex. Both shared and exclusive views must
# end before that call; the foreign wait contract grants exclusive lease use.
for kind in lease; do
for name in shared exclusive; do
    log="$TMP_DIR/core-$kind-$name-view-wait.log"
    status=0
    env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" \
        check "$ROOT_DIR/tests/fixtures/async/core_${kind}_${name}_view_wait.seen" \
        >"$log" 2>&1 || status=$?
    [ "$status" -eq 1 ] && rg -Fq 'E_BORROW_CONFLICT' "$log" || {
        cat "$log" >&2
        echo "FAIL: core $kind $name view survived a condition wait" >&2
        exit 1
    }
done
done

# Generic owned queue state must keep the actual payload destructor through
# the native callback boundary, including physical inline Data and Strings.
for profile in fast release undefined address; do
    # It counts payload destructor calls, so it runs migrated (drops on).
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 compile_case "$profile" owned-queue "$ROOT_DIR/tests/fixtures/async/shared_owned_queue.seen"
done

echo "PASS: fixed-worker typed execution in fast and release/ThinLTO"
