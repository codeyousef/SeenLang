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
    # A `borrow dyn` result handing back a borrowed argument keeps that
    # argument's box alive past the call (free, method, static and imported
    # callees) and never drops the caller's object.
    compile_case "$profile" dyn-borrowed-result "$ROOT_DIR/tests/codegen/dyn_borrowed_result/main.seen"
    rg -Fxq 'borrowed results 444 drops 5' "$TMP_DIR/dyn-borrowed-result-$profile.log"
    rg -Fxq 'PASS: borrowed dyn results outlive their call and never own the object' "$TMP_DIR/dyn-borrowed-result-$profile.log"
done
echo 'PASS: dynamic Void calls, mixed return types, same- and cross-module trait defaults, dyn ownership and borrowed dyn results in fast release UBSan and ASan'
