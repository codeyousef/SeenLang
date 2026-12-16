#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT/scripts/seen_cache_args.sh"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-value-call-boxing
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/value-call-boxing.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=value-call-boxing
FIXTURE_REUSE_OBJECTS=1
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_PACKAGE_CLIENT="${SEEN_PACKAGE_CLIENT:-$ROOT/.seen/agent-tools/seen-pkg}" GOPROXY=off GOSUMDB=off
source "$ROOT/scripts/compiled_fixture_support.sh"
compile_case fast receiver-alias "$ROOT/compiler_seen/tests/method_receiver_alias.seen"
grep -Fxq 'PASS: method receiver aliases resolve in their actual lexical modules' "$TMP_DIR/receiver-alias-fast.log"
# The proof runs codegen with drop mode on (setDropModeEnabled(true)).
compile_fixture fast open-receiver "$ROOT/compiler_seen/tests/open_receiver_cleanup.seen"
run_fixture fast open-receiver
grep -Fxq 'PASS: open generic receiver ownership requires complete terminal consumption' "$TMP_DIR/open-receiver-fast.log"
# Same for the boxing proof: it enables drop mode itself.
compile_fixture fast boxing "$ROOT/compiler_seen/tests/value_call_boxing_codegen.seen"
run_fixture fast boxing
grep -Fxq 'PASS: Value call materialization and Option/Result box ABI' "$TMP_DIR/boxing-fast.log"
compile_case fast inference "$ROOT/compiler_seen/tests/value_count_inference.seen"
grep -Fxq 'PASS: explicit Value free infers one owned count without moving caller copies' "$TMP_DIR/inference-fast.log"
compile_case fast link-argument "$ROOT/compiler_seen/tests/link_argument_borrowing.seen"
grep -Fxq 'PASS: intrinsic link borrows without overriding declared shadows' "$TMP_DIR/link-argument-fast.log"
compile_case fast nullable-identity "$ROOT/compiler_seen/tests/nullable_call_construction.seen"
compile_case fast typed-closure-context "$ROOT/compiler_seen/tests/typed_closure_context.seen"
grep -Fxq 'PASS: final closure context preserves typed signatures before binding planning' "$TMP_DIR/typed-closure-context-fast.log"
compile_case fast closure-regions "$ROOT/compiler_seen/tests/closure_region_consumers.seen"
grep -Fxq 'PASS: closure blocks preserve region origins and parallel capture constraints' "$TMP_DIR/closure-regions-fast.log"
grep -Fxq 'PASS: nullable argument construction uses resolved wrapper identity' "$TMP_DIR/nullable-identity-fast.log"
# Callback aliases spell a nullable result inside the signature, as TypeRef
# canonicalizes it: `fn(Int32) -> String?` is `(Int32) -> String?`.
compile_case fast parser-callback-types "$ROOT/compiler_seen/tests/parser_callback_types.seen"
grep -Fxq 'PASS: callback AST signatures, return nullability, source positions and recovery' "$TMP_DIR/parser-callback-types-fast.log"
# Foreign scalar ABI metadata survives resets without leaking, and module
# startup globals replaced by a reset are released (LeakSanitizer).
for profile in fast address; do
    compile_case "$profile" foreign-scalar-abi "$ROOT/compiler_seen/tests/foreign_scalar_abi.seen"
    grep -Fxq 'PASS: target-specific foreign scalar ABI metadata and reset' "$TMP_DIR/foreign-scalar-abi-$profile.log"
done
compile_case fast async-captures "$ROOT/compiler_seen/tests/async_capture_inference.seen"
grep -Fxq 'PASS: async suspension capture inference follows live parameter roots' "$TMP_DIR/async-captures-fast.log"
compile_case fast future-identity "$ROOT/compiler_seen/tests/future_type_identity.seen"
grep -Fxq 'PASS: intrinsic Future ownership and await types preserve nominal identity' "$TMP_DIR/future-identity-fast.log"
for collection in map vec; do
    invalid="$ROOT/tests/fixtures/value-count-inference/native_inline_$collection.seen"
    if run_compiler compile "$invalid" "$TMP_DIR/native-inline-$collection" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        >"$TMP_DIR/native-inline-$collection.log" 2>&1; then
        echo "FAIL: native $collection accepted an unsupported inline slot" >&2
        exit 1
    fi
    grep -Fq 'error[E_NATIVE_STORAGE_LAYOUT]' "$TMP_DIR/native-inline-$collection.log"
done
compile_case fast nominal "$ROOT/tests/fixtures/value-count-inference/nominal_native_name.seen"
grep -Fxq 'PASS: nominal same-name collection keeps typed source ABI' "$TMP_DIR/nominal-fast.log"
invalid="$ROOT/tests/fixtures/destructor-signatures/reuse-invalid.seen"
if run_compiler check "$invalid" >"$TMP_DIR/destructor-reuse.log" 2>&1; then
    echo "FAIL: destructor receiver remained usable after consumption" >&2
    exit 1
fi
grep -Fq 'error[E_OWNERSHIP_USE_AFTER_MOVE]' "$TMP_DIR/destructor-reuse.log"
for invalid_name in borrow borrowed-result; do
    invalid="$ROOT/tests/fixtures/destructor-signatures/$invalid_name-invalid.seen"
    if run_compiler check "$invalid" >"$TMP_DIR/destructor-$invalid_name.log" 2>&1; then
        echo "FAIL: destructor consumed a borrowed receiver ($invalid_name)" >&2
        exit 1
    fi
    grep -Fq 'error[E_OWNERSHIP_MOVE_FROM_PLACE]' "$TMP_DIR/destructor-$invalid_name.log"
done
invalid="$ROOT/tests/fixtures/destructor-signatures/same-type-child-invalid.seen"
if run_compiler check "$invalid" >"$TMP_DIR/destructor-child.log" 2>&1; then
    echo "FAIL: destructor authority escaped to another owner with the same type" >&2
    exit 1
fi
grep -Fq 'error[E_DROP_NOT_OWNER]' "$TMP_DIR/destructor-child.log"
run_compiler check "$ROOT/tests/fixtures/destructor-signatures/actual-this-valid.seen" \
    >"$TMP_DIR/destructor-this.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" destructor-class "$ROOT/tests/fixtures/destructor-signatures/class-drop.seen"
    compile_case "$profile" projected-transfer "$ROOT/tests/fixtures/destructor-signatures/projected-transfer.seen"
    grep -Fxq 'PASS: canonical class destructors consume and release complete owners once' "$TMP_DIR/destructor-class-$profile.log"
    compile_case "$profile" future-owner "$ROOT/tests/fixtures/safety-region/happy/async_future_heap_frame.seen"
    grep -Fxq 'PASS: Future frames escape lexical regions and drop exactly once' "$TMP_DIR/future-owner-$profile.log"
    compile_case "$profile" nullable "$ROOT/tests/fixtures/implicit-nullable-call-owners/main.seen"
    grep -Fxq 'PASS: implicit nullable arguments own payload and bound temporary lifetime' "$TMP_DIR/nullable-$profile.log"
    compile_case "$profile" pending "$ROOT/tests/fixtures/pending-call-owners/main.seen"
    grep -Fxq 'PASS: pending ordinary and String arguments clean all early exits' "$TMP_DIR/pending-$profile.log"
done
source="$ROOT/tests/fixtures/value-count-inference/main.seen"
run_compiler check "$source" --explain-conventions >"$TMP_DIR/value-counts.check" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" value-counts "$source"
    grep -Fxq 'PASS: annotation-free Value count sinks preserve caller copies' "$TMP_DIR/value-counts-$profile.log"
done
compile_case fast native-pointer-types "$ROOT/compiler_seen/tests/native_pointer_expression_types.seen"
grep -Fxq 'PASS: native CString and pointer casts preserve authoritative expression types' "$TMP_DIR/native-pointer-types-fast.log"
for profile in fast release undefined address; do
    compile_case "$profile" native-pointer-loads "$ROOT/tests/fixtures/native-pointer-expression-types/main.seen"
    grep -Fxq 'PASS: native pointer loads use actual UInt8 UInt32 and Int32 widths' "$TMP_DIR/native-pointer-loads-$profile.log"
done
compile_case fast nested-generic-context "$ROOT/compiler_seen/tests/nested_generic_argument_context.seen"
grep -Fxq 'PASS: nested generic argument contexts preserve declared canonical instantiations' "$TMP_DIR/nested-generic-context-fast.log"
for profile in fast release undefined address; do
    compile_case "$profile" nested-generic-wrappers "$ROOT/tests/fixtures/nested-generic-argument-context/main.seen"
    grep -Fxq 'PASS: nested generic wrappers and method results retain actual types' "$TMP_DIR/nested-generic-wrappers-$profile.log"
done
for profile in fast release undefined address; do
    compile_case "$profile" pointer-receiver "$ROOT/tests/fixtures/temporary-pointer-receiver/main.seen"
    grep -Fxq 'PASS: fresh pointer receivers park as handle words and release once' "$TMP_DIR/pointer-receiver-$profile.log"
done
echo 'PASS: guarded Value call and box boundaries'
# The inherited-layout proof also enables drop mode itself.
compile_fixture fast inherited-layout "$ROOT/compiler_seen/tests/inherited_owner_layout.seen"
run_fixture fast inherited-layout
grep -Fxq 'PASS: inherited descriptors preserve canonical body and concrete cleanup authority' "$TMP_DIR/inherited-layout-fast.log"
compile_case fast bound-method-identity "$ROOT/compiler_seen/tests/bound_method_identity.seen"
grep -Fxq 'PASS: generic methods resolve exact definition-scoped trait bounds' "$TMP_DIR/bound-method-identity-fast.log"

# construction-entry inspects fresh module IR below, so disable object cache reuse only here.
FIXTURE_REUSE_OBJECTS=0
for profile in fast release undefined address; do
    compile_case "$profile" construction-entry "$ROOT/tests/fixtures/construction-temp-entry/main.seen"
    grep -Fxq 'PASS: construction entry spills scale and preserve early-exit cleanup' "$TMP_DIR/construction-entry-$profile.log"
    sed -n '/^define .*@build(/,/^}/p' "$TMP_DIR/construction-entry-$profile-ir/seen_module_0.ll" > "$TMP_DIR/construction-build-$profile.ll"
    if ! rg -q 'call i64 @.*__new\(\)' "$TMP_DIR/construction-build-$profile.ll"; then
        echo 'FAIL: Result error propagation did not construct its concrete destination' >&2
        exit 1
    fi
    if rg -q "scalar receiver method not resolved.*methodName='new'|@__seen_nullchk\(i64 0," "$TMP_DIR/construction-build-$profile.ll"; then
        echo 'FAIL: Result error propagation used a null value receiver as its destination type' >&2
        exit 1
    fi
done
