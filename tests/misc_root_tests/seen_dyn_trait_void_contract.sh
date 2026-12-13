#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-dyn-trait-void
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/dyn-trait-void.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=dyn-trait-void
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
for profile in fast release undefined address; do
    compile_case "$profile" lifecycle "$ROOT_DIR/tests/codegen/test_dyn_trait_void.seen"
    rg -Fq 'PASS: dynamic Void dispatch preserves arguments nonvoid returns and exactly-once cleanup' "$TMP_DIR/lifecycle-$profile.log"
    # Trait default methods: per-implementor instances reached by direct,
    # dyn and bound calls, overrides kept, allocator baseline restored.
    compile_case "$profile" trait-defaults "$ROOT_DIR/tests/codegen/test_trait_default_methods.seen"
    rg -Fxq 'PASS: trait default methods in direct dyn and bound calls' "$TMP_DIR/trait-defaults-$profile.log"
    # Defaults of a trait declared in another module: instantiated in the
    # implementing module (using the trait module's own helpers) and reached
    # from a third module by direct, dyn and bound calls.
    compile_case "$profile" trait-defaults-modules "$ROOT_DIR/tests/codegen/trait_default_modules/main.seen"
    rg -Fxq 'PASS: cross-module trait default methods in direct dyn and bound calls' "$TMP_DIR/trait-defaults-modules-$profile.log"
    # dyn ownership: boxes own their objects (fields, own parameters,
    # returns, array elements, dyn? fields, locals) and drop them through the
    # vtable drop slot; borrowed dyn arguments are views; a consuming dyn call
    # takes the object and frees the box. Exact drop counts, no leaked bytes.
    compile_case "$profile" dyn-ownership "$ROOT_DIR/tests/codegen/test_dyn_ownership.seen"
    for line in 'field result 41 drops 1 leaked 0' 'views result 21 drops 1 leaked 0' \
        'own result 8 drops 2 leaked 0' 'literal result 2 drops 3 leaked 0' \
        'array result 6 drops 3 leaked 0' 'return result 13 drops 2 leaked 0' \
        'consume result 12 drops 0 leaked 0' \
        'PASS: dyn boxes own their objects; borrowed dyn arguments are views'; do
        rg -Fxq "$line" "$TMP_DIR/dyn-ownership-$profile.log"
    done
    # Borrowed dyn views: a box the result cannot hold ends with its call
    # statement; a `borrow dyn` result handing back a borrowed argument keeps
    # that argument's box until the borrowing frame exits (free, method,
    # static and imported callees, repeated views, loop-carried views,
    # views forwarded through a call and a return). Exact drops, no leaked
    # bytes.
    compile_case "$profile" dyn-borrowed-result "$ROOT_DIR/tests/codegen/dyn_borrowed_result/main.seen"
    for line in 'borrowed result 444 drops 5 leaked 0' 'statement result 200 drops 1 leaked 0' \
        'repeated result 150 drops 1 leaked 0' 'loop-carried result 9 drops 3 leaked 0' \
        'forwarded result 10 drops 1 leaked 0' \
        'PASS: borrowed dyn views live exactly as long as their borrow'; do
        rg -Fxq "$line" "$TMP_DIR/dyn-borrowed-result-$profile.log"
    done
    # dyn results follow the trait method's result convention: owned class,
    # Array, nullable, Option and String results (fresh, moved-out fields,
    # copied String fields) are dropped by the caller, also as statement
    # values and receivers; `r: borrow T` results lent from fields are not.
    compile_case "$profile" dyn-owned-results "$ROOT_DIR/tests/codegen/dyn_owned_results/main.seen"
    for line in 'owned result 14646 leaked 0' 'lent result 250 drops 0 leaked 0 kept 4' \
        'PASS: dyn call results follow the trait result convention'; do
        rg -Fxq "$line" "$TMP_DIR/dyn-owned-results-$profile.log"
    done
done
# An implementation whose result convention differs from the trait method's
# is rejected when its class is boxed as the trait.
for invalid in "$ROOT_DIR"/tests/codegen/dyn_owned_results/invalid/*.seen; do
    code="$(sed -n '1s|^// EXPECT: ||p' "$invalid")"
    [ -n "$code" ] || { echo "FAIL: $invalid names no expected code" >&2; exit 1; }
    log="$TMP_DIR/dyn-result-invalid-$(basename "$invalid" .seen).log"
    status=0
    run_compiler compile "$invalid" "$TMP_DIR/dyn-result-invalid-$(basename "$invalid" .seen)" --fast \
        > "$log" 2>&1 || status=$?
    case "$status" in
        0) echo "FAIL: nonconforming dyn result accepted: $invalid" >&2; exit 1 ;;
        124|125|126|127|137|143) exit "$status" ;;
    esac
    rg -Fq "error[$code]" "$log"
done
# A view cannot be made to outlive the frame that owns its box: storing it,
# returning it as an owner or past its object's block, capturing it in an
# escaping closure, or replacing its object is rejected.
for invalid in "$ROOT_DIR"/tests/codegen/dyn_borrowed_result/invalid/*.seen; do
    code="$(sed -n '1s|^// EXPECT: ||p' "$invalid")"
    [ -n "$code" ] || { echo "FAIL: $invalid names no expected code" >&2; exit 1; }
    log="$TMP_DIR/dyn-view-invalid-$(basename "$invalid" .seen).log"
    status=0
    run_compiler check "$invalid" > "$log" 2>&1 || status=$?
    case "$status" in
        0) echo "FAIL: escaping dyn view accepted: $invalid" >&2; exit 1 ;;
        124|125|126|127|137|143) exit "$status" ;;
    esac
    rg -Fq "error[$code]" "$log"
    rg -q -F -- "--> $invalid:" "$log"
done
echo 'PASS: dynamic Void calls, mixed return types, same- and cross-module trait defaults, dyn ownership, borrowed dyn views and dyn result conventions in fast release UBSan and ASan; escaping views and nonconforming dyn results rejected'
