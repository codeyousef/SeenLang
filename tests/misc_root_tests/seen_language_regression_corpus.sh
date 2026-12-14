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
    tests/codegen/test_global_string_owned_assignment.seen
    tests/codegen/test_borrowed_string_if_selection.seen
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
    tests/codegen/test_nullable_comparisons.seen
    tests/codegen/test_static_class_return_regression.seen
    tests/codegen/test_string_interpolation_edges.seen
    tests/codegen/test_string_literal_escape_codegen.seen
    tests/codegen/test_string_param_literal_regression.seen
    tests/codegen/test_string_ordering.seen
    tests/codegen/test_utf8_string_apis.seen
    tests/codegen/test_function_type_arguments.seen
    tests/codegen/test_newline_paren_statement.seen
    tests/codegen/test_void_method_calls.seen
    tests/test_elseif.seen
    tests/codegen/test_if_expression_statement_branches.seen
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

# If expressions whose branches hold statements: exact values, and a branch
# value in a position the statement parser cannot lower is a diagnostic, not a
# link error.
IF_BRANCHES="$TMP_DIR/tests_codegen_test_if_expression_statement_branches"
"$IF_BRANCHES" >"$TMP_DIR/if-branches.out" 2>&1
grep -Fxq 'lastValue(4) = 9' "$TMP_DIR/if-branches.out" &&
    grep -Fxq 'earlyReturn(-3) = -1' "$TMP_DIR/if-branches.out" &&
    grep -Fxq 'nested(30, 2) = 280' "$TMP_DIR/if-branches.out" &&
    grep -Fxq 'pickLabel(2) = even-2' "$TMP_DIR/if-branches.out" &&
    grep -Fxq 'collected(3) = 23' "$TMP_DIR/if-branches.out" &&
    grep -Fxq 'pickCounter(7) = 22' "$TMP_DIR/if-branches.out" &&
    [ "$(grep -c 'negative: early return' "$TMP_DIR/if-branches.out")" = 1 ] &&
    grep -Fxq 'PASS: if expressions with statement branches' "$TMP_DIR/if-branches.out" || {
    echo "FAIL: if expression branch values differ" >&2
    cat "$TMP_DIR/if-branches.out" >&2
    exit 1
}
IF_POSITION="$TMP_DIR/if-position.seen"
printf '%s\n' 'fun pick(x: Int) r: Int { return x }' 'fun main() r: Int {' \
    '    let v = pick(if true {' '        let t = 1' '        t' '    } else { 2 })' \
    '    return v' '}' >"$IF_POSITION"
if run_compiler compile "$IF_POSITION" "$TMP_DIR/if-position" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/if-position.log" 2>&1; then
    echo "FAIL: an if expression with statement branches inside a call compiled" >&2
    exit 1
fi
grep -Fq 'E_IF_EXPRESSION_POSITION' "$TMP_DIR/if-position.log" || {
    echo "FAIL: a misplaced if expression must report E_IF_EXPRESSION_POSITION" >&2
    tail -c 4096 "$TMP_DIR/if-position.log" >&2
    exit 1
}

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
# Kotlin operator precedence (`a ?: 0 > 0` is `(a ?: 0) > 0`, named checks
# `in`/`!in`/`is`/`!is` between elvis and comparison, chained `?:`, Bool?
# and Float? elvis payloads), nullable comparisons (==, !=, ordering on checked locals, !!, in, when
# literal arms in every number spelling), declared operators (operator+ ...
# operator==, unary operator- and operator!, on T? operands, in `in` and
# `when` guards), data struct equality (field by field, Kotlin data-class
# semantics) and Kotlin `when` forms (subject-less, expression values, several
# values per arm, in/!in, is/!is with smart casts, guards, a subject
# evaluated once) give the same results in every profile, never a constant.
# Every method `seen check` accepts on a builtin value (String, Char, the
# integer and float types, Bool, Array, Vec, StringBuilder, map insert)
# links and returns the right value.
for case in "test_nullable_comparisons|nullable comparisons" \
    "test_builtin_method_contract|builtin methods" \
    "test_declared_operators|declared operators" \
    "test_data_struct_equality|data struct equality" \
    "test_when_expressions|when expressions" \
    "test_operator_precedence|operator precedence"; do
    fixture="${case%%|*}"
    expected="${case#*|}"
    source="$ROOT_DIR/tests/codegen/$fixture.seen"
    for flags in "--fast" "--release" "--fast --sanitize address" "--fast --sanitize undefined"; do
        label=$(printf '%s' "$flags" | tr -c 'a-z' '_')
        binary="$TMP_DIR/$fixture$label"
        # shellcheck disable=SC2086
        if ! (cd "$(dirname "$source")" && run_compiler compile "$source" \
            "$binary" $flags ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"}) \
            >"$TMP_DIR/$fixture$label.compile.log" 2>&1; then
            echo "FAIL: $fixture did not compile ($flags)" >&2
            tail -c 8192 "$TMP_DIR/$fixture$label.compile.log" >&2
            exit 1
        fi
        if [ "$flags" = "--fast --sanitize address" ]; then
            if ! timeout --foreground --kill-after=5s 120s \
                bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
                --address-layout default --target-root "$TMP_DIR" \
                --compile-log "$TMP_DIR/$fixture$label.compile.log" -- \
                "$binary" >"$TMP_DIR/$fixture$label.out" 2>&1 ||
                ! grep -Eq "^PASS: $expected [0-9]+\$" "$TMP_DIR/$fixture$label.out"; then
                echo "FAIL: $expected results differ ($flags)" >&2
                cat "$TMP_DIR/$fixture$label.out" >&2
                exit 1
            fi
        elif ! timeout --foreground 120s "$binary" >"$TMP_DIR/$fixture$label.out" 2>&1 ||
            ! grep -Eq "^PASS: $expected [0-9]+\$" "$TMP_DIR/$fixture$label.out"; then
            echo "FAIL: $expected results differ ($flags)" >&2
            cat "$TMP_DIR/$fixture$label.out" >&2
            exit 1
        fi
    done
done
# An unchecked nullable ordering operand and `in` on a String are rejected.
NULLCMP_ORDER="$TMP_DIR/nullable-order.seen"
printf '%s\n' 'fun maybe() r: Int? { return 3 }' 'fun main() r: Int {' \
    '    let i = maybe()' '    if i > 2 { return 1 }' '    return 0' '}' >"$NULLCMP_ORDER"
if run_compiler compile "$NULLCMP_ORDER" "$TMP_DIR/nullable-order" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/nullable-order.log" 2>&1; then
    echo "FAIL: ordering an unchecked Int? compiled" >&2
    exit 1
fi
grep -Fq 'E_NULLABLE_UNCHECKED' "$TMP_DIR/nullable-order.log" || {
    echo "FAIL: ordering an unchecked Int? must report E_NULLABLE_UNCHECKED" >&2
    tail -c 4096 "$TMP_DIR/nullable-order.log" >&2
    exit 1
}
NULLCMP_IN="$TMP_DIR/membership-string.seen"
printf '%s\n' 'fun main() r: Int {' '    let s = "abc"' '    if "b" in s { return 1 }' \
    '    return 0' '}' >"$NULLCMP_IN"
if run_compiler compile "$NULLCMP_IN" "$TMP_DIR/membership-string" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/membership-string.log" 2>&1; then
    echo "FAIL: \`in\` on a String compiled (it would never match)" >&2
    exit 1
fi
grep -Fq '`in` needs an Array' "$TMP_DIR/membership-string.log" || {
    echo "FAIL: \`in\` on a String must report E012" >&2
    tail -c 4096 "$TMP_DIR/membership-string.log" >&2
    exit 1
}
# `x!!` on a value that is never null is dead code: an error, where Kotlin
# warns.
NONNULL_ASSERT="$TMP_DIR/non-null-assertion.seen"
printf '%s\n' 'fun main() r: Int {' '    let n = 3' '    return n!!' '}' >"$NONNULL_ASSERT"
if run_compiler compile "$NONNULL_ASSERT" "$TMP_DIR/non-null-assertion" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/non-null-assertion.log" 2>&1; then
    echo "FAIL: \`n!!\` on an Int compiled" >&2
    exit 1
fi
grep -Fq 'E_UNNECESSARY_NON_NULL_ASSERTION' "$TMP_DIR/non-null-assertion.log" || {
    echo "FAIL: \`n!!\` on an Int must report E_UNNECESSARY_NON_NULL_ASSERTION" >&2
    tail -c 4096 "$TMP_DIR/non-null-assertion.log" >&2
    exit 1
}
# A `?.` result (`x?.m()`, `x?.field`) is nullable: ordering it or binding it
# where a class value is required reports E_NULLABLE_UNCHECKED, once per site.
SAFE_UNCHECKED="$ROOT_DIR/tests/fixtures/safe-calls/unchecked_safe_call_result.seen"
if run_compiler compile "$SAFE_UNCHECKED" "$TMP_DIR/safe-unchecked" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/safe-unchecked.log" 2>&1; then
    echo "FAIL: an unchecked ?. result compiled" >&2
    exit 1
fi
safe_unchecked_count=$(sed -E 's/\x1b\[[0-9;]*m//g' "$TMP_DIR/safe-unchecked.log" |
    grep -c 'error\[E_NULLABLE_UNCHECKED\]' || true)
[ "$safe_unchecked_count" -eq 3 ] || {
    echo "FAIL: unchecked ?. results must report E_NULLABLE_UNCHECKED 3 times, got $safe_unchecked_count" >&2
    tail -c 4096 "$TMP_DIR/safe-unchecked.log" >&2
    exit 1
}
# `when` rejections: a non-Bool condition, a `when` value with no `else`,
# an `is` test that no run-time information could decide, and a subject
# binding (`when (let x = e)`) inside an operand, where hoisting it would
# change evaluation order.
for case in "when-binding-position|E_WHEN_SUBJECT_BINDING|fun f(n: Int) r: Int { return n }|fun main() r: Int {|    let total = 1 + when (let x = f(2)) {|        2 -> x|        else -> 0|    }|    return total|}" \
    "when-condition|E_WHEN_CONDITION_NOT_BOOL|fun main() r: Int {|    let n = 3|    return when {|        n -> 1|        else -> 0|    }|}" \
    "when-exhaustive|E_WHEN_NOT_EXHAUSTIVE|fun main() r: Int {|    let n = 3|    let v = when {|        n > 1 -> 1|    }|    return v|}" \
    "when-subject-exhaustive|E_WHEN_NOT_EXHAUSTIVE|fun pick(s: String) r: Int {|    return when (s) {|        \"a\", \"b\" -> 1|    }|}|fun main() r: Int { return pick(\"a\") }" \
    "when-is|E_WHEN_IS_UNCHECKABLE|fun pick(n: Int) r: Int {|    return when (n) {|        is String -> 1|        else -> 0|    }|}|fun main() r: Int { return pick(1) }"; do
    name="${case%%|*}"
    rest="${case#*|}"
    code="${rest%%|*}"
    source_text="${rest#*|}"
    source="$TMP_DIR/$name.seen"
    printf '%s\n' "$source_text" | tr '|' '\n' >"$source"
    if run_compiler compile "$source" "$TMP_DIR/$name" --fast \
        ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/$name.log" 2>&1; then
        echo "FAIL: $name compiled; it must report $code" >&2
        exit 1
    fi
    grep -Fq "$code" "$TMP_DIR/$name.log" || {
        echo "FAIL: $name must report $code" >&2
        tail -c 4096 "$TMP_DIR/$name.log" >&2
        exit 1
    }
done
# `a?.b.c` with a nullable `b` is rejected (Kotlin: write `a?.b?.c`), for a
# nullable field and a nullable method result, with the `?.` suggestion.
SAFE_LINK="$ROOT_DIR/tests/fixtures/safe-calls/nullable_link_in_safe_chain.seen"
if run_compiler compile "$SAFE_LINK" "$TMP_DIR/safe-link" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/safe-link.log" 2>&1; then
    echo "FAIL: a plain link after a nullable ?. link compiled" >&2
    exit 1
fi
safe_link_count=$(sed -E 's/\x1b\[[0-9;]*m//g' "$TMP_DIR/safe-link.log" |
    grep -c 'error\[E_NULLABLE_UNCHECKED\]' || true)
[ "$safe_link_count" -eq 2 ] && grep -Fq "write '?.v' to skip the rest of the chain" "$TMP_DIR/safe-link.log" || {
    echo "FAIL: a plain link after a nullable ?. link must report E_NULLABLE_UNCHECKED twice, suggesting '?.v'" >&2
    tail -c 4096 "$TMP_DIR/safe-link.log" >&2
    exit 1
}
echo "PASS: ${#PROGRAMS[@]} language regression programs @syscall rejection @cfg features nullable comparisons declared operators data struct equality ?. results nullable chain links and when expressions"
