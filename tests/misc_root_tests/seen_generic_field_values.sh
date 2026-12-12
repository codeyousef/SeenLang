#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-generic-field-values
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/generic-field-values.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=generic-field-values
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
compile_case fast oop-generic-classes "$ROOT_DIR/tests/oop/test_generic_classes.seen"
grep -Fxq 'OOP Generic Classes Results: 10/10' "$TMP_DIR/oop-generic-classes-fast.log"
run_compiler compile "$ROOT_DIR/compiler_seen/tests/physical_layout_refresh_identity.seen" \
    "$TMP_DIR/physical-layout-refresh" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$TMP_DIR/physical-layout-refresh.compile.log" 2>&1
timeout --foreground --kill-after=5s 60s "$TMP_DIR/physical-layout-refresh" \
    >"$TMP_DIR/physical-layout-refresh.run.log" 2>&1
grep -Fxq 'PASS: graph layout refresh preserves exact declaration owner' \
    "$TMP_DIR/physical-layout-refresh.run.log"
# Module-owned function, class-row, Array and drop-glue identities. Held
# migration, like generic_parameter_lookup below: the test keeps the global
# binding registry (moduleFunctionBindingRegistryImpl) in locals across calls
# that use it, which all-rules checking rejects. Compile it under the
# unmigrated switch until it is rewritten around that accessor.
SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" compile \
    "$ROOT_DIR/compiler_seen/tests/module_function_identity.seen" \
    "$TMP_DIR/module-function-identity" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$TMP_DIR/module-function-identity.compile.log" 2>&1
timeout --foreground --kill-after=5s 60s "$TMP_DIR/module-function-identity" \
    >"$TMP_DIR/module-function-identity.run.log" 2>&1
grep -Fxq 'PASS: hosted native symbols follow lexical module ownership and preserve explicit ABI' \
    "$TMP_DIR/module-function-identity.run.log"
# Held LocalTypeEnv migration: this compiler test aliases the global
# generic-aggregate registry into LocalTypeEnv.new and resolveLocalTypes,
# which store it, so all-rules checking correctly rejects it. Compile it
# under the unmigrated switch, like the compiler modules it calls; remove
# this override with that migration.
SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" compile \
    "$ROOT_DIR/compiler_seen/tests/generic_parameter_lookup.seen" \
    "$TMP_DIR/metadata-lookup" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$TMP_DIR/metadata-lookup.compile.log" 2>&1
timeout --foreground --kill-after=5s 60s "$TMP_DIR/metadata-lookup" \
    >"$TMP_DIR/metadata-lookup.run.log" 2>&1
grep -Fxq 'PASS: scoped generic metadata lookup without whole-table allocations' \
    "$TMP_DIR/metadata-lookup.run.log"
run_compiler compile "$ROOT_DIR/compiler_seen/tests/ast_plan_ownership.seen" \
    "$TMP_DIR/ast-plan-ownership" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$TMP_DIR/ast-plan-ownership.compile.log" 2>&1
timeout --foreground --kill-after=5s 60s "$TMP_DIR/ast-plan-ownership" \
    >"$TMP_DIR/ast-plan-ownership.run.log" 2>&1
grep -Fxq 'PASS: AST plans own metadata independently of source lifetime' \
    "$TMP_DIR/ast-plan-ownership.run.log"
# Same held LocalTypeEnv migration as generic_parameter_lookup above: this
# test passes one registry to lexical collection, local types and convention
# inference, which store it. Compile under the unmigrated switch; run without.
SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" compile "$ROOT_DIR/compiler_seen/tests/nullable_header_contract.seen" \
    "$TMP_DIR/nullable-header-contract" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$TMP_DIR/nullable-header-contract.compile.log" 2>&1
timeout --foreground --kill-after=5s 60s "$TMP_DIR/nullable-header-contract" \
    >"$TMP_DIR/nullable-header-contract.run.log" 2>&1
grep -Fxq 'PASS: nullable header ownership metadata preserves payload convention and provenance' \
    "$TMP_DIR/nullable-header-contract.run.log"
global_fixture="$ROOT_DIR/tests/fixtures/generic-field-values/nullable-globals.seen"
run_compiler check "$global_fixture" > "$TMP_DIR/nullable-globals-check.log" 2>&1
if run_compiler check "$ROOT_DIR/tests/fixtures/generic-field-values/nullable-global-invalid.seen" \
    > "$TMP_DIR/nullable-global-invalid.log" 2>&1; then
    echo 'FAIL: unchecked nullable global receiver passed check' >&2
    exit 1
fi
grep -Fq 'E_NULLABLE_UNCHECKED' "$TMP_DIR/nullable-global-invalid.log"
if run_compiler check "$ROOT_DIR/tests/fixtures/generic-field-values/nullable-global-owner-invalid.seen" \
    > "$TMP_DIR/nullable-global-owner-invalid.log" 2>&1; then
    echo 'FAIL: startup transferred a nullable header owned by another global' >&2
    exit 1
fi
grep -Fq 'E_OWNERSHIP_MOVE_FROM_PLACE' "$TMP_DIR/nullable-global-owner-invalid.log"
compile_case fast nullable-globals "$global_fixture"
grep -Fxq 'PASS: nullable globals preserve boxed values and per-thread initialization' "$TMP_DIR/nullable-globals-fast.log"
source="$ROOT_DIR/tests/fixtures/generic-field-values/main.seen"
run_compiler check "$source" > "$TMP_DIR/values-check.log" 2>&1
run_compiler check "$ROOT_DIR/tests/fixtures/generic-field-values/context-argument/main.seen" \
    > "$TMP_DIR/context-argument-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" scalar-field-arguments "$ROOT_DIR/tests/fixtures/scalar-field-arguments/main.seen"
    grep -Fxq 'PASS: physical scalar field arguments match declared ABI' "$TMP_DIR/scalar-field-arguments-$profile.log"
    compile_case "$profile" prepared-replay "$ROOT_DIR/tests/fixtures/generic-field-values/prepared-replay.seen"
    grep -Fxq 'PASS: prepared generic validation rematerializes sole class owners for ABI registration' "$TMP_DIR/prepared-replay-$profile.log"
    compile_case "$profile" array-swap "$ROOT_DIR/tests/fixtures/generic-field-values/array-swap.seen"
    compile_case "$profile" owner-cleanup "$ROOT_DIR/tests/fixtures/generic-owner-cleanup/main.seen"
    compile_case "$profile" values "$source"
    compile_case "$profile" transitive "$ROOT_DIR/tests/fixtures/generic-field-values/transitive/main.seen"
    compile_case "$profile" context-argument "$ROOT_DIR/tests/fixtures/generic-field-values/context-argument/main.seen"
    grep -Fxq 'PASS: context-typed generic arguments check across modules' "$TMP_DIR/context-argument-$profile.log"
done
echo 'PASS: declared generic parameter field and method values'
