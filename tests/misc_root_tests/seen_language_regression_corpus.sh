#!/usr/bin/env bash
# Compile and run standalone language, codegen and runtime regression programs.
# Each program checks its own results and must exit 0; flag cases check the
# behaviour the flag promises.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-language-regression-corpus
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- \
        bash "$0" "$@"
fi
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ARTIFACT_ROOT="$SEEN_ARTIFACT_ROOT"
TMP_DIR="$(mktemp -d "$ARTIFACT_ROOT/seen-language-corpus.XXXXXX")"
cleanup() {
    local status=$?
    case "$TMP_DIR" in
        "$ARTIFACT_ROOT"/seen-language-corpus.*)
            if [ "$status" -eq 0 ]; then rm -rf -- "$TMP_DIR"; else
                echo "Preserved corpus artifacts: $TMP_DIR" >&2; fi
            ;;
        *) echo "refusing to remove unexpected test path: $TMP_DIR" >&2; return 1 ;;
    esac
}
trap cleanup EXIT

run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }

PROGRAMS=(
    tests/codegen/test_char_param_literal_regression.seen
    tests/codegen/test_class_method_indexof_regression.seen
    tests/codegen/test_class_method_return_receiver_regression.seen
    tests/codegen/test_cross_module_const.seen
    tests/codegen/test_float64_abi_mapping.seen
    tests/codegen/test_fixed_width_array_storage.seen
    tests/codegen/test_float_param_promotion.seen
    tests/codegen/test_function_global_value.seen
    tests/codegen/test_implicit_zero_receiver_methodcall_regression.seen
    tests/codegen/test_imported_class_methods_regression.seen
    tests/codegen/test_literal_set_membership.seen
    tests/codegen/test_loop_binding_statement.seen
    tests/codegen/test_explicit_nullable_type_argument.seen
    tests/codegen/test_reexported_class_import.seen
    tests/codegen/test_unsafe_expression.seen
    tests/codegen/test_when_assignment_arms.seen
    tests/codegen/test_nullable_data_narrowing.seen
    tests/codegen/test_map_extension_receiver.seen
    tests/codegen/test_extension_unused_receiver.seen
    tests/codegen/test_module_and_array_regressions.seen
    tests/codegen/test_native_map_bool_lookup.seen
    tests/codegen/test_nullable_field_member_write.seen
    tests/codegen/test_static_class_return_regression.seen
    tests/codegen/test_string_interpolation_edges.seen
    tests/codegen/test_string_literal_escape_codegen.seen
    tests/codegen/test_string_param_literal_regression.seen
    tests/codegen/test_string_ordering.seen
    tests/codegen/test_function_type_arguments.seen
    tests/codegen/test_newline_paren_statement.seen
    tests/codegen/test_void_method_calls.seen
    tests/test_elseif.seen
    tests/test_short_circuit.seen
    tests/memory/test_region_basic.seen
    tests/memory/test_region_strategies.seen
    tests/oop/test_inheritance.seen
    tests/oop/test_operator_overload.seen
    tests/p2/test_json_serialize.seen
    tests/p2/test_json_deserialize.seen
    tests/p3/test_placement.seen
    tests/p3/test_small_vec.seen
    tests/misc_root_tests/test_method_name.seen
    tests/misc_root_tests/test_class_global_func.seen
    tests/misc_root_tests/test_arena.seen
)

for relative in "${PROGRAMS[@]}"; do
    name=$(printf '%s' "${relative%.seen}" | tr '/' '_')
    if ! (cd "$(dirname "$ROOT_DIR/$relative")" &&
        run_compiler compile "$ROOT_DIR/$relative" "$TMP_DIR/$name" \
            --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"}) >"$TMP_DIR/$name.compile.log" 2>&1; then
        echo "FAIL: $relative did not compile" >&2
        tail -c 8192 "$TMP_DIR/$name.compile.log" >&2
        exit 1
    fi
    if ! timeout --foreground 120s "$TMP_DIR/$name" >"$TMP_DIR/$name.run.log" 2>&1; then
        echo "FAIL: $relative exited nonzero" >&2
        tail -c 8192 "$TMP_DIR/$name.run.log" >&2
        exit 1
    fi
done

# Invalid @syscall names are rejected by the deterministic profile.
if run_compiler compile "$ROOT_DIR/tests/misc_root_tests/test_syscall_invalid.seen" \
    "$TMP_DIR/syscall-invalid" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --profile deterministic \
    >"$TMP_DIR/syscall-invalid.log" 2>&1; then
    echo "FAIL: deterministic profile accepted an invalid @syscall" >&2
    exit 1
fi
# @cfg(feature: ...) selects code, and objects built with a different feature
# set are never reused: both compiles share one private object cache.
CFG_CACHE="$TMP_DIR/cfg-object-cache"
CFG_SOURCE="$ROOT_DIR/tests/codegen/test_cfg_feature.seen"
if ! SEEN_OBJECT_CACHE_DIR="$CFG_CACHE" run_compiler compile "$CFG_SOURCE" \
    "$TMP_DIR/cfg-loud" --fast --feature loud >"$TMP_DIR/cfg-loud.log" 2>&1; then
    echo "FAIL: @cfg(feature: \"loud\") code did not compile with --feature loud" >&2
    tail -c 4096 "$TMP_DIR/cfg-loud.log" >&2
    exit 1
fi
[ "$("$TMP_DIR/cfg-loud")" = "probe 1" ] || {
    echo "FAIL: --feature loud build did not run the feature code" >&2; exit 1; }
if SEEN_OBJECT_CACHE_DIR="$CFG_CACHE" run_compiler compile "$CFG_SOURCE" \
    "$TMP_DIR/cfg-quiet" --fast >"$TMP_DIR/cfg-quiet.log" 2>&1; then
    echo "FAIL: a build without --feature loud reused or kept the feature-only function" >&2
    exit 1
fi
grep -Fq "probe" "$TMP_DIR/cfg-quiet.log" && ! grep -Fq "optimizer rejected" "$TMP_DIR/cfg-quiet.log" || {
    echo "FAIL: calling a @cfg-excluded function must be a diagnostic, not invalid IR" >&2
    tail -c 4096 "$TMP_DIR/cfg-quiet.log" >&2
    exit 1
}
# Assignment arms of `when` and if-expression side effects store exactly once.
WHEN_ARMS="$TMP_DIR/tests_codegen_test_when_assignment_arms"
"$WHEN_ARMS" >"$TMP_DIR/when-arms.out" 2>&1
printf '%s\n' 'pickInt(2) = 5' 'pickInt(3) = 11' 'pickInt(9) = 0' \
    'pickLabel(Light) = light-2' 'pickLabel(Dark) = dark-7' 'fields = 101 72' \
    'sideEffect(true) = 71' 'sideEffect(false) = 92' 'PASS: when assignment arms' \
    >"$TMP_DIR/when-arms.expected"
cmp -s "$TMP_DIR/when-arms.expected" "$TMP_DIR/when-arms.out" || {
    echo "FAIL: when assignment arm output differs" >&2
    diff "$TMP_DIR/when-arms.expected" "$TMP_DIR/when-arms.out" >&2 || true
    exit 1
}
echo "PASS: ${#PROGRAMS[@]} language regression programs @syscall rejection and @cfg features"
