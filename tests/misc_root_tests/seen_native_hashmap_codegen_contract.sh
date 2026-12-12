#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT/scripts/seen_cache_args.sh"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-native-hashmap-codegen
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/native-hashmap-codegen.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=native-hashmap-codegen
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_INTERNAL_UNMIGRATED_TESTS=0
source "$ROOT/scripts/compiled_fixture_support.sh"
for profile in fast release undefined address; do
    compile_case "$profile" map "$ROOT/tests/fixtures/native-hashmap-ownership/main.seen"
    for suffix in '' _str _str_str _int_str; do
        rg -q "call i1 @HashMap_insert${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
        rg -q "call i64 @HashMap_tryPut${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
        rg -q "call i64 @HashMap_tryReserve${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
        rg -q "call i64 @HashMap_tryWithCapacity${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
        for method in hashKey bucketIndex findEntryIndex tryResize; do
            rg -q "call i64 @seen_hashmap_native_${method}${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
        done
        rg -q "call i1 @seen_hashmap_native_keysEqual${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
        for method in initializeBuckets writeEntry markRemoved resize reserve insertWithHash; do
            rg -q "call void @seen_hashmap_native_${method}${suffix}\\(" "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
        done
    done
    rg -q 'call void @HashMap_setDropCallbacks' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    rg -q 'call ptr @seen_arr_repack_words\(ptr .*, i64 4, i32 0\)' "$TMP_DIR/map-$profile-ir"/seen_module_*.ll
    grep -Fxq 'PASS: native HashMap String and owned value lifecycle' \
        "$TMP_DIR/map-$profile.log"
    compile_case "$profile" result-shadow "$ROOT/tests/fixtures/native-hashmap-ownership/result_shadow.seen"
    grep -Fxq 'PASS: native and nominal Result ownership' "$TMP_DIR/result-shadow-$profile.log"
    compile_case "$profile" remove-class "$ROOT/tests/fixtures/native-hashmap-ownership/remove_class_values.seen"
    grep -Fxq 'PASS: HashMap class value removal ownership' "$TMP_DIR/remove-class-$profile.log"
    compile_case "$profile" nullable-compare "$ROOT/tests/fixtures/native-hashmap-ownership/nullable_value_compare.seen"
    grep -Fxq 'PASS: nullable Int compares its payload' "$TMP_DIR/nullable-compare-$profile.log"
    compile_case "$profile" default-temporary "$ROOT/tests/fixtures/native-hashmap-ownership/get_or_default_temporary.seen"
    grep -Fxq 'PASS: getOrDefault temporary defaults drop exactly once' "$TMP_DIR/default-temporary-$profile.log"
    grep -Fq "getOrDefault default owned until the binding's scope ends" "$TMP_DIR/default-temporary-$profile-ir"/seen_module_*.ll
    grep -Fq "getOrDefault default owned by the assigned binding" "$TMP_DIR/default-temporary-$profile-ir"/seen_module_*.ll
done
compile_case fast split "$ROOT/tests/fixtures/native-hashmap-ownership/split/main.seen"
grep -Fxq 'PASS: split-module native map reserve' "$TMP_DIR/split-fast.log"
compile_case fast nominal-reserve "$ROOT/tests/fixtures/native-hashmap-ownership/nominal_reserve.seen"
grep -Fxq 'PASS: nominal reserve keeps its declaration' "$TMP_DIR/nominal-reserve-fast.log"
grep -Fq 'Found 1 modules' "$TMP_DIR/nominal-reserve-fast.compile.log"
status=0
run_compiler compile "$ROOT/tests/fixtures/native-hashmap-ownership/forged_header.seen" \
    "$TMP_DIR/forged-header" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --frozen \
    >"$TMP_DIR/forged-header.log" 2>&1 || status=$?
case "$status" in
    0) echo 'FAIL: raw HashMap header construction accepted' >&2; exit 1 ;;
    1) grep -Fq 'error[E_NATIVE_COLLECTION_CONSTRUCTION]' "$TMP_DIR/forged-header.log" ;;
    *) exit "$status" ;;
esac
status=0
run_compiler compile "$ROOT/tests/fixtures/native-hashmap-ownership/remove_default_reuse.seen" \
    "$TMP_DIR/remove-default-reuse" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --frozen \
    >"$TMP_DIR/remove-default-reuse.log" 2>&1 || status=$?
case "$status" in
    0) echo 'FAIL: removeOrDefault default reused after its move' >&2; exit 1 ;;
    1) grep -Fq "error[E_OWNERSHIP_USE_AFTER_MOVE]: 'sentinel' is used after it was moved" \
        "$TMP_DIR/remove-default-reuse.log" ;;
    *) exit "$status" ;;
esac
echo 'PASS: native HashMap ownership in fast/release/UBSan/ASan'
