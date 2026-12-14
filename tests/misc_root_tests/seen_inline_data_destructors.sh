#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-inline-data-destructors
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/inline-data-destructors.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=inline-data-destructors
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_PACKAGE_CLIENT="${SEEN_PACKAGE_CLIENT:-$ROOT/.seen/agent-tools/seen-pkg}" GOPROXY=off GOSUMDB=off
source "$ROOT/scripts/compiled_fixture_support.sh"
compile_case fast lowering "$ROOT/compiler_seen/tests/inline_value_fields_codegen.seen"
grep -Fxq 'PASS: inline value member callbacks' "$TMP_DIR/lowering-fast.log"
# A data struct that shares a legacy bootstrap row's name keeps one by-value
# parameter ABI at definitions, declarations and call sites.
compile_case fast legacy-data-abi "$ROOT/compiler_seen/tests/legacy_data_value_abi.seen"
grep -Fxq 'PASS: legacy data rows and same-named data structs keep one parameter ABI' "$TMP_DIR/legacy-data-abi-fast.log"
# The compiler's legacy TypeNode row takes the inline Value protocol (kind 9,
# memberwise retain/release) only in drop mode; Array-owning rows take none.
compile_case fast legacy-value-row "$ROOT/compiler_seen/tests/legacy_value_row_protocol.seen"
grep -Fxq 'PASS: the legacy TypeNode row takes the inline Value protocol only in drop mode' "$TMP_DIR/legacy-value-row-fast.log"
# The compiler parser's legacy inline TypeNode (nested-field overwrite with a
# call result, owning arguments) under every safety rule.
compile_case fast parser-import "$ROOT/tests/fixtures/inline-data-destructors/parser-import.seen"
grep -Fxq 'PASS: the compiler parser compiles and runs with every safety rule' "$TMP_DIR/parser-import-fast.log"
invalid="$ROOT/tests/fixtures/inline-data-destructors/positional-reuse-invalid.seen"
if run_compiler check "$invalid" >"$TMP_DIR/positional-reuse-invalid.log" 2>&1; then
    echo 'FAIL: positional Data construction copied a move-only Array owner' >&2
    exit 1
fi
grep -Fq 'error[E_OWNERSHIP_USE_AFTER_MOVE]' "$TMP_DIR/positional-reuse-invalid.log"
for fixture in default-own-invalid default-class-own-invalid default-borrow-invalid default-inherited-own-invalid; do
    if run_compiler check "$ROOT/tests/fixtures/inline-data-destructors/$fixture.seen" >"$TMP_DIR/$fixture.log" 2>&1; then
        echo "FAIL: owning construction accepted invalid omitted default: $fixture" >&2
        exit 1
    fi
    grep -Fq 'error[E_BORROW_ESCAPES]' "$TMP_DIR/$fixture.log"
done
for fixture in temporary immutable type overlap; do
    if run_compiler check "$ROOT/tests/fixtures/copy-ref/$fixture-invalid.seen" >"$TMP_DIR/copy-ref-$fixture-invalid.log" 2>&1; then
        echo "FAIL: Copy ref accepted an invalid caller slot: $fixture" >&2
        exit 1
    fi
    case "$fixture" in
        temporary) diagnostic=E_BORROW_REF_PLACE ;;
        immutable) diagnostic=E_BORROW_IMMUTABLE ;;
        type) diagnostic=E_BORROW_REF_TYPE ;;
        overlap) diagnostic=E_BORROW_EXCLUSIVE_OVERLAP ;;
    esac
    grep -Fq "error[$diagnostic]" "$TMP_DIR/copy-ref-$fixture-invalid.log"
done
for profile in fast release undefined address; do
    compile_case "$profile" copy-ref "$ROOT/tests/fixtures/copy-ref/main.seen"
    grep -Fxq 'PASS: explicit Copy ref preserves caller slots concrete widths and exact counts' "$TMP_DIR/copy-ref-$profile.log"
    for fixture in lifecycle overwrite heap-paths destructor-heap-order closure drain positional copy-intrinsics region-drop legacy-type-node legacy-name-value user-bootstrap-names; do
        compile_case "$profile" "$fixture" "$ROOT/tests/fixtures/inline-data-destructors/$fixture.seen"
        case "$fixture" in
            lifecycle) expected='PASS: inline Data lifecycle preserves zero moves returns and exact counts' ;;
            overwrite) expected='PASS: inline overwrites preserve path flags and initialized zero values' ;;
            heap-paths) expected='PASS: finite heap-place flags preserve in-place destruction timing' ;;
            destructor-heap-order) expected='PASS: destructor heap paths preserve exact cleanup order' ;;
            closure) expected='PASS: closure entry spills and exit cleanup preserve inline destructors' ;;
            drain) expected='PASS: inline destructor drains clean suffixes on break return continue cancel resume' ;;
            positional) expected='PASS: positional Data constructors preserve defaults ownership rollback and exact counts' ;;
            copy-intrinsics) expected='PASS: Copy parameter intrinsics preserve caller values and exact counts' ;;
            region-drop) expected='PASS: region Data destructors run once at exit in reverse order' ;;
            legacy-type-node) expected='PASS: legacy inline TypeNode overwrites and arguments keep exact counts' ;;
            legacy-name-value) expected='PASS: a data struct named TypeNode keeps the Value ABI and exact counts' ;;
            user-bootstrap-names) expected='PASS: user types named like compiler AST types keep their own layouts' ;;
        esac
        grep -Fxq "$expected" "$TMP_DIR/$fixture-$profile.log"
    done
done
echo 'PASS: inline Data destructor ownership contract'
