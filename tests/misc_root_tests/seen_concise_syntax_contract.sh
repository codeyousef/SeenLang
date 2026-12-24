#!/usr/bin/env bash
# Concise syntax: primary-constructor class headers with field defaults,
# single-expression functions, the sized Array<T>(n) { i -> ... } builder,
# named constructor arguments and required-field checks.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-concise-syntax
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURES="$ROOT_DIR/tests/fixtures/concise-syntax"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/concise-syntax.XXXXXX")"
export SEEN_DATA_PATH="$ROOT_DIR/languages"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/concise-syntax.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved concise-syntax artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

run_compiler() {
    bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

expect_output() {
    local fixture=$1 language=$2 expected=$3
    local output="$WORK_DIR/$fixture"
    local graph_modules=${4:-}
    local graph_flags=(${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"})
    if [ -n "$graph_modules" ]; then
        # A cache hit emits no module IR; the graph count needs fresh codegen.
        graph_flags=(--no-cache --emit-module-ir-dir "$WORK_DIR/$fixture-ir")
    fi
    run_compiler compile "$FIXTURES/happy/$fixture.seen" "$output" \
        --fast --jobs 1 --opt-jobs 1 --language "$language" ${graph_flags[@]+"${graph_flags[@]}"}
    if [ -n "$graph_modules" ]; then
        local actual_modules
        actual_modules=$(find "$WORK_DIR/$fixture-ir" -maxdepth 1 -type f -name 'seen_module_*.ll' | wc -l)
        [ "$actual_modules" -eq "$graph_modules" ] || {
            echo "FAIL: $fixture graph has $actual_modules modules, expected $graph_modules" >&2
            return 1
        }
    fi
    local actual
    actual="$(timeout --foreground --kill-after=5s 60s "$output")"
    if [ "$actual" != "$expected" ]; then
        echo "FAIL: $fixture printed unexpected output" >&2
        diff <(printf '%s\n' "$expected") <(printf '%s\n' "$actual") >&2 || true
        exit 1
    fi
}

# Compiles a happy fixture with the address sanitizer; the program must print
# the expected output and the sanitizer must report nothing.
expect_asan_clean() {
    local fixture=$1 expected=$2
    run_compiler compile "$FIXTURES/happy/$fixture.seen" \
        "$WORK_DIR/${fixture}_asan" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --fast --jobs 1 \
        --opt-jobs 1 --sanitize=address \
        >"$WORK_DIR/${fixture}_asan.compile.log" 2>&1 || {
        tail -n 40 "$WORK_DIR/${fixture}_asan.compile.log" >&2
        echo "FAIL: $fixture did not compile with ASan" >&2
        exit 1
    }
    local asan_status=0
    timeout --foreground --kill-after=5s 120s \
        bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
        --target-root "$WORK_DIR" \
        --compile-log "$WORK_DIR/${fixture}_asan.compile.log" \
        -- "$WORK_DIR/${fixture}_asan" \
        >"$WORK_DIR/${fixture}_asan.out" \
        2>"$WORK_DIR/${fixture}_asan.err" || asan_status=$?
    if [ "$asan_status" -ne 0 ] ||
        [ "$(cat "$WORK_DIR/${fixture}_asan.out")" != "$expected" ] ||
        grep -Eq "AddressSanitizer|LeakSanitizer|runtime error:" \
            "$WORK_DIR/${fixture}_asan.err"; then
        echo "FAIL: $fixture under ASan (exit $asan_status)" >&2
        cat "$WORK_DIR/${fixture}_asan.out" \
            "$WORK_DIR/${fixture}_asan.err" >&2
        exit 1
    fi
}

expect_output primary_constructor en "point 3 14
literal 1 2
config svc:3:42 hits=102 tags=2 last=102
named db:3:5 hits=100 tags=0
positional api:7:42
color 258
white 765
pair 11
tree 2 3 0
defaults 2 9 calls=1"

expect_output array_builder en "evens 5 0 8
names 4 n2 extra
typed 12
entities 6 1095
once 4 calls=1
blocks 49
table 3 4 23
empty 0
returned 9 8
reassigned 2 9
grid 3 3
reset 5 -4"

expect_output expression_body en "fns 8 12 v7 6
methods 12 14 25"

expect_output cross_module en "cross local 5 6 remote 1 6"

expect_output named_and_derived en "rect 3 9 r3x3 10 4 1 r4x4 12 r2x6 25
opts 3 1 30 3 7
tagged 7
once 2 102 -5"

expect_output compound_positions en "positions 10 18 -3"

expect_output defer_exits en "1ba|dc|2c|e3ee||fEf|fEPg|f4g rv=10 e=12 p1err=1 p2=2 ok=10 some=20 lit=30,31"

expect_output arabic_defer ar "arabic-defer 22"

# A defer inside a closure runs once, when the closure returns: it was left
# registered for the enclosing function's exits (printed again there, or
# failing to link when the captured name was not in scope), and the
# enclosing function's defers ran at the closure's exits.
defer_closure_expected="each 1 of 1
each 2 of 1
v 1 20
closure body
closure defer 2
work exit a
r 2
end
main exit"
expect_output defer_closure en "$defer_closure_expected"
expect_asan_clean defer_closure "$defer_closure_expected"

# Kotlin `?.` calls and chains: no call on a null receiver, the receiver
# evaluated once, the rest of a chain skipped, `!!` and `?:` on a chain. A
# `?.` value is a real `T?`: present zero values (0, false, "") stay present
# through `?:`, `!!`, `== null`, bindings, arguments, returns and text.
safe_calls_expected="call 7 -1 calls=1
string 7 -1
once 6 -1 finds=2
chain 3 -1 6 -1 calls=1
calls 8 -1 140 -1
nested 70 -1 -1
label <n3 none
assert 3 70 -9
bang 10 4
zero 0 0 [] false true
null false true true false true false
bang0 0 2 0
kept 0 null [] 0 null 0
either 0 null
pass 0 7 0 take 2 5
ext 1 -1"
expect_output safe_calls en "$safe_calls_expected"
expect_asan_clean safe_calls "$safe_calls_expected"

expect_output inherited_fields en "inherit c 4 2 d 4 7 4 3"

expect_output block_lambda en "lambda 17 15 15 10 calls=2 plain=6 base=5"

# Each closure body has its own expression cache (registers are per function).
expect_output closure_expression_cache en "cache 4 5 6 5"

expect_output prelude en "prelude 6 1 2 1"

expect_output prelude_explicit_and_shadow en "explicit 1 shadow 105"

expect_output arabic_prelude ar "arabic-prelude 42 1"

expect_output prelude_no_code_names en "Result
Some" 1
expect_output prelude_shadow_function en "shadow 105" 1
expect_output prelude_shadow_alias en "alias 42" 2
expect_output arabic_prelude_shadow ar "arabic-shadow 105" 1

# A data struct given to a positional constructor is stored whole and its
# temporary literal is released, as with struct-literal construction; the
# same program under the address sanitizer reports nothing.
positional_expected="positional 1 3 9
labelled box 4 5 6
rounds 516390 leaked 0"
expect_output positional_data_field en "$positional_expected"
expect_asan_clean positional_data_field "$positional_expected"

# assert is in the implicit prelude: no import needed, an explicit import
# still works, a local declaration wins (no prelude module joins the graph),
# and a failing assert stops the program with its message.
expect_output prelude_assert en "assert 42"
expect_output prelude_assert_explicit en "assert explicit"
expect_output prelude_assert_shadow en "local assert" 1
expect_output arabic_prelude_assert ar "arabic-assert 42"
run_compiler compile "$FIXTURES/happy/prelude_assert_fails.seen" \
    "$WORK_DIR/prelude_assert_fails" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --fast --jobs 1 --opt-jobs 1
assert_status=0
timeout --foreground --kill-after=5s 60s "$WORK_DIR/prelude_assert_fails" \
    >"$WORK_DIR/prelude_assert_fails.out" 2>"$WORK_DIR/prelude_assert_fails.err" ||
    assert_status=$?
if [ "$assert_status" -eq 0 ] ||
    ! grep -Fxq before "$WORK_DIR/prelude_assert_fails.out" ||
    grep -Fxq after "$WORK_DIR/prelude_assert_fails.out" ||
    ! grep -Fq "one is not more than two" "$WORK_DIR/prelude_assert_fails.err"; then
    echo "FAIL: a failing assert did not stop with its message (exit $assert_status)" >&2
    cat "$WORK_DIR/prelude_assert_fails.out" "$WORK_DIR/prelude_assert_fails.err" >&2
    exit 1
fi

expect_output static_constants en "static 16777216 fixed 2 4294967296 8589934592 7 3"

expect_output arabic_static_constants ar "arabic-static 42"

expect_output arabic_concise ar "arabic 11 5 42 16 33 6 17"

expect_output immutable_field_controls en "fields 7 3 2"

expect_output call_arity en "arity 103 6 103 12 17 5 8 12"
expect_output call_argument_types en "types 7 3 42 2 102 3"
expect_output distinct_conversions en "distinct 5 19 5 14 6"

# Trailing lambdas: a block after a call's parentheses or a name is the
# last argument, for functions, methods, extensions and constructors; the
# `{` of an if, while, for or match head still opens its body.
expect_output trailing_lambda en "trailing 4 5 9 12 4 34 42 101 10 13 7 inc:42 21 3 4
blocks 1211 3 5"
expect_output arabic_trailing_lambda ar "arabic-trailing 40 2 4"

check_rejected() {
    local fixture=$1 code=$2
    set +e
    local rejected_output
    rejected_output="$(run_compiler check "$FIXTURES/invalid/$fixture.seen" 2>&1)"
    local rejected_status=$?
    set -e
    if [ "$rejected_status" -eq 0 ] ||
        ! grep -Fq "$code" <<<"$rejected_output"; then
        echo "FAIL: $fixture did not fail with $code" >&2
        printf '%s\n' "$rejected_output" >&2
        exit 1
    fi
}

check_rejected data_mutable_field E_DATA_MUTABLE_FIELD
check_rejected immutable_data_store E_FIELD_IMMUTABLE
check_rejected immutable_class_store E_FIELD_IMMUTABLE
check_rejected immutable_field_reference E_FIELD_IMMUTABLE
check_rejected immutable_nested_store E_FIELD_IMMUTABLE
check_rejected immutable_inherited_store E_FIELD_IMMUTABLE
check_rejected immutable_field_replace E_FIELD_IMMUTABLE
check_rejected immutable_field_take E_FIELD_IMMUTABLE
check_rejected immutable_field_swap E_FIELD_IMMUTABLE
check_rejected immutable_field_compound E_FIELD_IMMUTABLE
check_rejected immutable_method_store E_FIELD_IMMUTABLE
check_rejected static_runtime_initializer E_STATIC_CONSTANT_INITIALIZER
check_rejected static_mutable E_STATIC_MUTABLE
check_rejected static_assignment E_STATIC_IMMUTABLE
check_rejected static_instance_field E_STATIC_MEMBER
check_rejected builder_argument E_ARRAY_BUILDER_POSITION
check_rejected builder_untyped E_ARRAY_BUILDER_TYPE
check_rejected builder_no_index E_ARRAY_BUILDER_INDEX
check_rejected builder_no_value E_ARRAY_BUILDER_VALUE
check_rejected builder_two_sizes E_ARRAY_BUILDER_SIZE
check_rejected duplicate_field E_DUPLICATE_FIELD
check_rejected missing_field_literal E_MISSING_FIELD
check_rejected missing_field_positional E_MISSING_FIELD
check_rejected missing_field_cross_module E_MISSING_FIELD
check_rejected native_vec_missing_field_literal E_MISSING_FIELD
check_rejected user_vec_missing_field E_MISSING_FIELD
check_rejected unknown_named_argument E_UNKNOWN_FIELD
check_rejected unknown_method_class "E_UNKNOWN_METHOD]: 'Counter' has no method 'reset'"
check_rejected unknown_method_inherited "E_UNKNOWN_METHOD]: 'Square' has no method 'perimeter'"
check_rejected unknown_method_bound "E_UNKNOWN_METHOD]: type parameter 'T' has no method 'label'"
check_rejected unknown_method_native_map "E_UNKNOWN_METHOD]: 'HashMap' has no method 'put'; use insert(key, value)"
check_rejected unknown_method_ordered_map "E_UNKNOWN_METHOD]: 'BTreeMap' has no method 'firstKey'"
check_rejected unknown_method_compat_map "E_UNKNOWN_METHOD]: 'Map' has no method 'insert'; use put(key, value)"
check_rejected unknown_method_imported_ordered_map "E_UNKNOWN_METHOD]: 'BTreeMap' has no method 'length'"
# Builtin values (String, scalars, Array, unimported Vec and StringBuilder)
# have exactly the methods code generation lowers, with their argument counts.
check_rejected unknown_method_builtin_array "E_UNKNOWN_METHOD]: 'Array' has no method 'forEach'"
check_rejected unknown_method_builtin_scalar "E_UNKNOWN_METHOD]: 'Int' has no method 'frob'"
check_rejected unknown_method_scalar_alias "E_UNKNOWN_METHOD]: 'UInt8' has no method 'frob'"
check_rejected unknown_method_char_to_float "E_UNKNOWN_METHOD]: 'Char' has no method 'toFloat'; convert with toInt() first"
check_rejected unknown_method_string_codepoints "E_UNKNOWN_METHOD]: 'String' has no method 'lengthCodepoints'; use utf8CodepointLength(text)"
check_rejected unknown_method_array_element_search "E_UNKNOWN_METHOD]: 'Array<Bool>' has no method 'contains'; the native search and sort take Int, Float and String elements"
check_rejected unknown_method_unimported_builder "E_UNKNOWN_METHOD]: 'StringBuilder' has no method 'appendLine'; without importing StringBuilder from str.string"
check_rejected unknown_method_vec_size "E_UNKNOWN_METHOD]: 'Vec<Int>' has no method 'size'; use len()"
check_rejected unknown_static_builtin_array "E_UNKNOWN_METHOD]: 'Array' has no static method 'new'"
check_rejected builtin_method_arity "E_CALL_ARITY]: 'String.count' takes 1 argument but this call passes 0"
check_rejected unknown_chain_root "E_BINDING_UNKNOWN]: unknown binding 'info'"
check_rejected positional_after_named E_CONSTRUCTOR_ARGUMENT
check_rejected too_many_arguments E_CONSTRUCTOR_ARGUMENT
check_rejected duplicate_named_argument E_DUPLICATE_ARGUMENT
check_rejected default_reads_later_field E_DEFAULT_FIELD_ORDER
check_rejected inherited_missing_field E_MISSING_FIELD
check_rejected compound_in_lambda E_COMPOUND_TARGET
# Calls must match their callee's parameters (E_CALL_ARITY); code generation
# used to zero-fill missing arguments and drop extra ones.
check_rejected call_too_few_arguments "E_CALL_ARITY]: 'five' takes 5 arguments but this call passes 2; missing 'c', 'd', 'e'"
check_rejected call_too_many_arguments "E_CALL_ARITY]: 'pair' takes 1 to 2 arguments but this call passes 3"
check_rejected call_unknown_named_argument "E_CALL_ARITY]: 'scaled' has no parameter named 'size'"
check_rejected call_imported_arity "E_CALL_ARITY]: 'scaled' takes 1 to 2 arguments but this call passes 0; missing 'value'"
check_rejected call_method_arity "E_CALL_ARITY]: 'Account.deposit' takes 2 arguments but this call passes 1; missing 'fee'"
check_rejected call_static_arity "E_CALL_ARITY]: 'Account.new' takes 1 argument but this call passes 2"
check_rejected call_function_value_arity "E_CALL_ARITY]: function value 'f' takes 2 arguments but this call passes 1"
check_rejected trailing_lambda_not_function "E_CALL_ARITY]: a trailing lambda is passed as the last parameter of 'add', but 'y' is not a function"
check_rejected trailing_lambda_no_parameters "E_CALL_ARITY]: 'one' takes no arguments, so it cannot take a trailing lambda"
check_rejected trailing_lambda_skips_default "E_CALL_ARITY]: 'Box.scaled' takes its trailing lambda as 'f', so pass 'factor' in the parentheses before it"
check_rejected trailing_lambda_parameter_count "E_ARGUMENT_TYPE]: argument 'f' of 'apply' is a lambda taking 0 parameters, but the parameter is '(Int) -> Int'; name its parameter"
# Arguments must be of their parameter's type (E_ARGUMENT_TYPE).
check_rejected call_argument_type_string "E_ARGUMENT_TYPE]: argument 'x' of 'h' has type 'String', but the parameter is 'Int'"
check_rejected call_argument_type_class "E_ARGUMENT_TYPE]: argument 'p' of 'report'"
check_rejected call_argument_type_method "E_ARGUMENT_TYPE]: argument 'amount' of 'Account.deposit' has type 'Bool', but the parameter is 'Int'"
check_rejected call_argument_type_constructor "E_ARGUMENT_TYPE]: argument '2' of 'Point' has type 'String', but the parameter is 'Int'"
check_rejected call_argument_type_named "E_ARGUMENT_TYPE]: argument 'factor' of 'scaled' has type 'String', but the parameter is 'Int'"
check_rejected call_argument_type_function_value "E_ARGUMENT_TYPE]: argument 1 of function value 'inc' has type 'Bool', but the parameter is 'Int'"
# `==`/`!=` operands must have an equality relation (E012).
check_rejected equality_unrelated_result "E012]: cannot compare"
check_rejected equality_unrelated_enum "E012]: cannot compare"
check_rejected call_argument_type_function_parameter "E_ARGUMENT_TYPE]: argument 'f' of 'apply' has type 'Int', but the parameter is '(Int) -> Int'"
# A distinct type is its own type wherever a value meets a declared type;
# conversions are explicit (`x as Meters`).
check_rejected distinct_argument "E_DISTINCT_TYPE]: argument 'm' of 'pace' has type 'Seconds', but the parameter is 'Meters'"
check_rejected distinct_class_argument "E_DISTINCT_TYPE]: argument 'l' of 'take' has type 'Holder', but the parameter is 'Ledger'"
check_rejected distinct_class_argument "E_DISTINCT_TYPE]: argument '1' of 'Book' has type 'Holder', but the parameter is 'Ledger'"
check_rejected distinct_return "E_DISTINCT_TYPE]: a value of type 'Seconds' is used where 'Meters' is expected"
check_rejected distinct_let "E_DISTINCT_TYPE]: a value of type 'Int' is used where 'Meters' is expected"
check_rejected distinct_assignment "E_DISTINCT_TYPE]: cannot apply \`+\` to \`Meters\` and \`Seconds\`"
check_rejected distinct_assignment "E_DISTINCT_TYPE]: a value of type 'Seconds' is used where 'Meters' is expected"
check_rejected distinct_field "E_DISTINCT_TYPE]: a value of type 'Seconds' is used where 'Meters' is expected"
check_rejected distinct_array_element "E_DISTINCT_TYPE]: array element 2 has type 'Seconds', but element 1 has type 'Meters'"
check_rejected distinct_type_argument "E_DISTINCT_TYPE]: a value of type 'Array<Seconds>' is used where 'Array<Meters>' is expected"
check_rejected distinct_comparison "E012]: cannot compare \`Meters\` and \`Seconds\` with \`==\`"
check_rejected distinct_ordering "E012]: cannot compare \`Meters\` and \`Seconds\` with \`<\`"
check_rejected distinct_arithmetic "E_DISTINCT_TYPE]: cannot apply \`+\` to \`Meters\` and \`Seconds\`"

# A default that names a later field is reported once.
order_output="$(run_compiler check "$FIXTURES/invalid/default_reads_later_field.seen" 2>&1 || true)"
order_count="$(grep -c E_DEFAULT_FIELD_ORDER <<<"$order_output" || true)"
if [ "$order_count" != 1 ]; then
    echo "FAIL: E_DEFAULT_FIELD_ORDER reported $order_count times" >&2
    exit 1
fi

echo "PASS: concise class headers, field defaults, expression bodies and array builders"
