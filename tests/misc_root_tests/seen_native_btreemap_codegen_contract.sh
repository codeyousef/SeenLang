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
    compile_case "$profile" nominal "$ROOT/tests/fixtures/native-btreemap-ownership/nominal.seen"
    grep -Fxq 'PASS: nominal ordered name preserves source layout' "$TMP_DIR/nominal-$profile.log"
    compile_case "$profile" implicit-entry "$ROOT/tests/fixtures/native-btreemap-ownership/implicit_entry.seen"
    grep -Fxq 'PASS: implicit removed entry preserves the standard declaration' "$TMP_DIR/implicit-entry-$profile.log"
    compile_case "$profile" helpers "$ROOT/tests/fixtures/native-btreemap-ownership/helpers.seen"
    for suffix in '' _str _str_str _int_str; do
        for method in findIndex compareKeys; do
            rg -q "call i64 @seen_btree_native_${method}${suffix}\\(" "$TMP_DIR/helpers-$profile-ir"/seen_module_*.ll
        done
        for method in insertEntryAt removeEntryAt; do
            rg -q "call void @seen_btree_native_${method}${suffix}\\(" "$TMP_DIR/helpers-$profile-ir"/seen_module_*.ll
        done
    done
    rg -q 'call i64 @seen_btree_native_insertionIndex' "$TMP_DIR/helpers-$profile-ir"/seen_module_*.ll
    grep -Fxq 'PASS: native ordered helpers preserve typed entry ownership' "$TMP_DIR/helpers-$profile.log"
    compile_case "$profile" map "$ROOT/tests/fixtures/native-btreemap-ownership/main.seen"
    for suffix in '' _str _str_str _int_str; do
        rg -q "call i1 @BTreeMap_insert${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    done
    rg -q 'call void @BTreeMap_setDropCallbacks' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'Entry.__drop' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'ptrtoint ptr' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'inttoptr i64' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'Array<String>.__drop' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    grep -Fxq 'PASS: native BTreeMap String and owned value lifecycle' \
        "$TMP_DIR/map-$profile.log"
done
for negative in forged_header unsupported_key; do
    status=0
    run_compiler compile "$ROOT/tests/fixtures/native-btreemap-ownership/$negative.seen" \
        "$TMP_DIR/$negative" --fast --no-cache --frozen >"$TMP_DIR/$negative.log" 2>&1 || status=$?
    case "$status" in
        0) echo "FAIL: invalid native ordered map $negative accepted" >&2; exit 1 ;;
        1)
            if [ "$negative" = forged_header ]; then
                grep -Fq 'error[E_NATIVE_COLLECTION_CONSTRUCTION]' "$TMP_DIR/$negative.log"
            else
                grep -Fq 'error[E_NATIVE_ORDERED_KEY]' "$TMP_DIR/$negative.log"
            fi ;;
        *) exit "$status" ;;
    esac
done
echo 'PASS: native BTreeMap ownership in fast/release/UBSan/ASan'
