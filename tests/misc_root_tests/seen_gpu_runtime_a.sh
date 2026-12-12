#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-gpu-runtime-a
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/gpu-runtime-a.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=gpu-runtime-a
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
fixtures=(backend error limits device_info discovery operation device device_stress context_lease)
# Fixtures migrated to every 0.23 rule (automatic drop included) compile with
# the rules on whatever the caller's unmigrated-test switch says. A refused
# release hands its owner back (core.ownership.Refused).
fixture_switch() {
    case "$1" in
        operation|device|context_lease) echo 0 ;;
        *) echo "${SEEN_INTERNAL_UNMIGRATED_TESTS:-0}" ;;
    esac
}
for profile in fast release undefined address; do
    for name in "${fixtures[@]}"; do
        SEEN_INTERNAL_UNMIGRATED_TESTS=$(fixture_switch "$name") \
            compile_case "$profile" "$name" "$ROOT_DIR/tests/production_gpu_runtime/${name}_contract.seen"
    done
done
# Metadata and CPU-default imports must not discover or link an accelerator SDK.
readelf -d "$TMP_DIR/backend-fast" > "$TMP_DIR/cpu-default-libraries.txt"
if rg -i 'NEEDED.*(cuda|cudart|vulkan|amdhip|metal)' "$TMP_DIR/cpu-default-libraries.txt"; then
    echo 'FAIL: CPU-default metadata import linked an accelerator SDK' >&2
    exit 1
fi
FIXTURE_COMPILE_FLAGS=(--coverage)
coverage=()
for name in "${fixtures[@]}"; do
    export LLVM_PROFILE_FILE="$TMP_DIR/$name.profraw"
    SEEN_INTERNAL_UNMIGRATED_TESTS=$(fixture_switch "$name") \
        compile_case fast "coverage-$name" "$ROOT_DIR/tests/production_gpu_runtime/${name}_contract.seen"
    coverage+=(--fixture "$TMP_DIR/coverage-$name-fast" "$TMP_DIR/$name.profraw")
done
source "$ROOT_DIR/scripts/source_coverage_fixture_support.sh"
seen_verify_source_coverage "$TMP_DIR/foundations" "${coverage[@]}" \
    --source seen_std/src/compute/backend.seen \
    --source seen_std/src/compute/error.seen \
    --source seen_std/src/compute/limits.seen \
    --source seen_std/src/compute/capabilities.seen \
    --source seen_std/src/compute/device_info.seen \
    --source seen_std/src/compute/discovery.seen \
    --source seen_std/src/compute/operation.seen \
    --source seen_std/src/compute/provider.seen \
    --source seen_std/src/compute/device.seen \
    --source seen_std/src/compute/context_lease.seen
for name in device context context_lease; do
    # Every rule on: the fixture's callee really consumes its argument.
    if env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" check "$ROOT_DIR/tests/production_gpu_runtime/${name}_move_rejected.seen" > "$TMP_DIR/$name-move.log" 2>&1; then
        echo 'FAIL: GPU ownership transfer allowed use of the previous owner' >&2
        exit 1
    fi
    rg -Fq E_OWNERSHIP_USE_AFTER_MOVE "$TMP_DIR/$name-move.log"
    if run_compiler check "$ROOT_DIR/tests/production_gpu_runtime/${name}_share_rejected.seen" > "$TMP_DIR/$name-share.log" 2>&1; then
        echo 'FAIL: GPU owner was implicitly admitted to cross-thread sharing' >&2
        exit 1
    fi
    rg -Fq E_TYPE_BOUND "$TMP_DIR/$name-share.log"
done
FIXTURE_COMPILE_FLAGS=()
unset LLVM_PROFILE_FILE
compile_case fast metadata-fuzz "$ROOT_DIR/tests/production_gpu_runtime/metadata_fuzz.seen"
# Vulkan software-reference execution/coverage is a separate mandatory gate.
echo 'PASS: bounded GPU metadata ownership and foundation source coverage; hardware execution unverified'
