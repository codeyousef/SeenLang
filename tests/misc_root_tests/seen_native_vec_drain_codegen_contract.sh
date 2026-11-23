#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-native-vec-drain-codegen
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/native-vec-drain-codegen.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=native-vec-drain-codegen
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_INTERNAL_UNMIGRATED_TESTS=0
source "$ROOT/scripts/compiled_fixture_support.sh"
for profile in fast release undefined address; do
    compile_case "$profile" fallible "$ROOT/tests/fixtures/native-vec-drain/fallible_snapshot.seen"
    grep -Fxq 'PASS: fallible native Vec snapshot preserves typed success and error owners' "$TMP_DIR/fallible-$profile.log"
    compile_case "$profile" map "$ROOT/tests/fixtures/native-vec-drain/main.seen"
    if rg -q '^[[:space:]]*define[^@]*@"?Vec_drain"?\(' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll; then
        echo "FAIL: $profile emitted the source Vec.drain body over its runtime declaration" >&2
        exit 1
    fi
    rg -q 'call ptr @Vec_drain_str' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'call ptr @Vec_drain_layout\(ptr .*, i64 8, i32 0\)' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'call ptr @Vec_drain_layout\(ptr .*, i64 1, i32 0\)' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'call ptr @Vec_drain_layout\(ptr .*, i64 2, i32 0\)' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'call ptr @Vec_toArray_layout\(ptr .*, i64 4, i32 0\)' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'call i64 @Vec_tryToArray_layout\(ptr .*, i64 4, i32 0\)' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'Array<String>.__drop' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'Entry.__drop' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    grep -Fxq 'PASS: native Vec drain transfers owners and preserves typed snapshots' \
        "$TMP_DIR/map-$profile.log"
done
echo 'PASS: native Vec drain in fast/release/UBSan/ASan'
