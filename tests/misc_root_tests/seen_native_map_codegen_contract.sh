#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-native-map-codegen
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/native-map-codegen.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=native-map-codegen
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_INTERNAL_UNMIGRATED_TESTS=0
source "$ROOT/scripts/compiled_fixture_support.sh"
for profile in fast release undefined address; do
    compile_case "$profile" map "$ROOT/tests/fixtures/native-map-fallibility/main.seen"
    ir_modules=("$TMP_DIR/map-$profile-ir"/*.ll)
    for suffix in '' _str _str_str _int_str; do
        rg -q "call i64 @HashMap_tryPut${suffix}\\(" "${ir_modules[@]}"
        rg -q "call i64 @HashMap_tryReserve${suffix}\\(" "${ir_modules[@]}"
    done
    rg -q 'call i64 @Vec_tryPushOwned' "${ir_modules[@]}"
    rg -q 'ptrtoint ptr' "${ir_modules[@]}"
    rg -q 'inttoptr i64' "${ir_modules[@]}"
    rg -q 'Array<String>.__drop' "${ir_modules[@]}"
    rg -q 'Array<Float>.__drop' "${ir_modules[@]}"
    grep -Fxq 'PASS: ordinary native Map failure, nested owners and String Vec values' \
        "$TMP_DIR/map-$profile.log"
done
compile_case fast factory "$ROOT/tests/fixtures/native-map-fallibility/factory.seen"
grep -Fxq 'PASS: native Map factory returns its closed Result without an import' "$TMP_DIR/factory-fast.log"
echo 'PASS: normal native Map fallibility and ownership in fast/release/UBSan/ASan'
