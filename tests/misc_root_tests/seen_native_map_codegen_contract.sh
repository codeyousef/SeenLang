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
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/native-map-codegen.XXXXXX")"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
trap 'status=$?; [ "$status" -ne 0 ] || rm -rf -- "$WORK"; exit "$status"' EXIT
for profile in fast safe debug release; do
    flags=(--fast)
    if [ "$profile" != fast ]; then flags=(--profile "$profile"); fi
    mkdir -p "$WORK/$profile-ir"
    env SEEN_INTERNAL_UNMIGRATED_TESTS=0 bash "$ATTESTED" "$COMPILER" compile \
        "$ROOT/tests/fixtures/native-map-fallibility/main.seen" "$WORK/$profile" \
        "${flags[@]}" --no-cache --jobs 1 --opt-jobs 1 \
        --emit-module-ir-dir "$WORK/$profile-ir" >"$WORK/$profile.compile.log" 2>&1
    for suffix in '' _str _str_str _int_str; do
        rg -q "call i64 @HashMap_tryPut${suffix}\\(" "$WORK/$profile-ir"
        rg -q "call i64 @HashMap_tryReserve${suffix}\\(" "$WORK/$profile-ir"
    done
    rg -q 'ptrtoint ptr' "$WORK/$profile-ir"
    rg -q 'inttoptr i64' "$WORK/$profile-ir"
    rg -q 'Array<String>.__drop' "$WORK/$profile-ir"
    rg -q 'Array<Float>.__drop' "$WORK/$profile-ir"
    output="$(timeout --foreground --kill-after=5s 120s "$WORK/$profile")"
    [ "$output" = 'PASS: ordinary native Map failure, nested owners and String Vec values' ] || {
        printf '%s\n' "$output" >&2; exit 1;
    }
done
echo 'PASS: normal native Map fallibility and ownership in fast/safe/debug/release'
