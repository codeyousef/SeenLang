#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-native-btreemap-codegen
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/native-btreemap-codegen.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=native-btreemap-codegen
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_INTERNAL_UNMIGRATED_TESTS=0
source "$ROOT/scripts/compiled_fixture_support.sh"
for profile in fast release undefined address; do
    compile_case "$profile" map "$ROOT/tests/fixtures/native-btreemap-ownership/main.seen"
    for suffix in '' _str _str_str _int_str; do
        rg -q "call i1 @BTreeMap_insert${suffix}\\(" "$TMP_DIR/map-$profile-ir"
    done
    rg -q 'call void @BTreeMap_setDropCallbacks' "$TMP_DIR/map-$profile-ir"
    rg -q 'Entry.__drop' "$TMP_DIR/map-$profile-ir"
    rg -q 'ptrtoint ptr' "$TMP_DIR/map-$profile-ir"
    rg -q 'inttoptr i64' "$TMP_DIR/map-$profile-ir"
    rg -q 'Array<String>.__drop' "$TMP_DIR/map-$profile-ir"
    grep -Fxq 'PASS: native BTreeMap String and owned value lifecycle' \
        "$TMP_DIR/map-$profile.log"
done
echo 'PASS: native BTreeMap ownership in fast/release/UBSan/ASan'
