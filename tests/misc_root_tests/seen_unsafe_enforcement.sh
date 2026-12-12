#!/usr/bin/env bash
# FEL-3116: raw pointer and foreign operations outside `unsafe` are compile
# errors (E_UNSAFE_REQUIRED); the same operations compile and run inside
# `unsafe` blocks and `unsafe fun` bodies. There is no opt-out.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen-dev}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-unsafe-enforcement
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- \
        bash "$0" "$@"
fi
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ARTIFACT_ROOT="$SEEN_ARTIFACT_ROOT"
FIXTURES="$ROOT_DIR/tests/fixtures/safety-unsafe"

if [ -z "$ARTIFACT_ROOT" ] || [ ! -d "$ARTIFACT_ROOT" ] ||
    [ -L "$ARTIFACT_ROOT" ]; then
    echo "FAIL: SEEN_ARTIFACT_ROOT must name an existing project-local directory" >&2
    exit 1
fi
if [ ! -x "$COMPILER" ]; then
    echo "FAIL: compiler is not executable: $COMPILER" >&2
    exit 1
fi

# The fixtures are new-style code: compile them with every rule on.
run_compiler() {
    bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

WORK_DIR="$(mktemp -d "$ARTIFACT_ROOT/unsafe-enforcement.XXXXXX")"
cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$ARTIFACT_ROOT"/unsafe-enforcement.*)
            if [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ]; then
                rm -rf -- "$WORK_DIR" || true
            fi
            ;;
    esac
    return "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: unsafe enforcement: $1" >&2
    if [ "$#" -gt 1 ] && [ -f "$2" ]; then
        tail -n 60 "$2" >&2 || true
    fi
    exit 1
}

# name:line:operation text that the diagnostic must name.
REJECTED=(
    "raw_pointer_class_cast:3:a cast from a raw pointer to a class handle"
    "raw_address_cast:3:a cast to a raw pointer"
    "class_address_cast:3:a cast of a class handle to an integer address"
    "raw_address_deref:7:raw pointer dereference (*)"
    "deref:3:raw pointer dereference (*)"
    "address_of:4:address-of (&)"
    "ptr_store:3:low-level intrinsic 'ptr_store_i32'"
    "ptr_deref:3:low-level intrinsic 'ptr_deref_i32'"
    "ptr_add:3:low-level intrinsic 'ptr_add'"
    "pointer_arithmetic:3:arithmetic on a raw pointer of type '*Int'"
    "pointer_index:3:indexing through a raw pointer of type '*Int'"
    "pointer_index_store:3:indexing through a raw pointer of type '*Int'"
    "pointer_field:7:indexing through a raw pointer of type '*Int'"
    "pointer_call_result:7:indexing through a raw pointer of type '*Int'"
    "pointer_untyped_let:8:arithmetic on a raw pointer of type '*Int'"
    "extern_function_value:5:a function value of extern function 'getpid'"
    "unsafe_function_value:7:a function value of unsafe function 'readSlot'"
    "global_initializer:4:call to extern function 'getpid'"
    "mutable_global_read:11:reading shared mutable global 'shared'"
    "mutable_global_write:7:assigning shared mutable global 'counter'"
    "transmute:4:low-level intrinsic 'transmute<Float>'"
    "stack_alloc:3:low-level intrinsic 'stackAlloc'"
    "extern_c_call:5:call to extern function 'getpid'"
    "extern_call:5:call to extern function 'getppid'"
    "unsafe_fun_call:7:call to unsafe function 'readRaw'"
    "when_arm:3:low-level intrinsic 'ptr_deref_i32'"
    "after_unsafe_block:8:low-level intrinsic 'ptr_deref_i32'"
)

for entry in "${REJECTED[@]}"; do
    name=${entry%%:*}
    rest=${entry#*:}
    line=${rest%%:*}
    operation=${rest#*:}
    source_path="$FIXTURES/invalid/$name.seen"
    log="$WORK_DIR/reject-$name.log"

    if run_compiler check "$source_path" >"$log" 2>&1; then
        fail "check accepted invalid/$name.seen" "$log"
    fi
    grep -Fq "error[E_UNSAFE_REQUIRED]: $operation" "$log" ||
        fail "invalid/$name.seen did not report: $operation" "$log"
    grep -Fq -- "--> $source_path:$line:" "$log" ||
        fail "invalid/$name.seen did not report line $line" "$log"
    grep -Fq 'wrap it in an `unsafe` block' "$log" ||
        fail "invalid/$name.seen diagnostic has no fix guidance" "$log"
    if grep -Fq "[OK] Check passed" "$log"; then
        fail "invalid/$name.seen reported success" "$log"
    fi
done

value_log="$WORK_DIR/safe-value.log"
run_compiler check "$FIXTURES/valid/foreign_function_value.seen" >"$value_log" 2>&1 ||
    fail "a @safe foreign function value was rejected" "$value_log"

# `@safe` is a promise only a pointer-free foreign signature can make.
for entry in "safe_pointer_extern:3:raw pointer type '*Void'" \
    "safe_seen_function:3:only a foreign"; do
    name=${entry%%:*}; rest=${entry#*:}; line=${rest%%:*}; text=${rest#*:}
    log="$WORK_DIR/safe-$name.log"
    if run_compiler check "$FIXTURES/invalid/$name.seen" >"$log" 2>&1; then
        fail "check accepted invalid/$name.seen" "$log"
    fi
    grep -Fq "error[E_UNSAFE_SAFE_DECLARATION]" "$log" ||
        fail "invalid/$name.seen did not report E_UNSAFE_SAFE_DECLARATION" "$log"
    grep -Fq "$text" "$log" || fail "invalid/$name.seen did not say: $text" "$log"
    grep -Fq -- "--> $FIXTURES/invalid/$name.seen:$line:" "$log" ||
        fail "invalid/$name.seen did not report line $line" "$log"
done

# The gate is semantic: compile must stop before any code is generated.
compile_reject_log="$WORK_DIR/compile-reject.log"
if run_compiler compile "$FIXTURES/invalid/extern_c_call.seen" \
    "$WORK_DIR/compile-reject" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    >"$compile_reject_log" 2>&1; then
    fail "compile accepted invalid/extern_c_call.seen" "$compile_reject_log"
fi
grep -Fq "error[E_UNSAFE_REQUIRED]" "$compile_reject_log" ||
    fail "compile did not report E_UNSAFE_REQUIRED" "$compile_reject_log"
[ ! -e "$WORK_DIR/compile-reject" ] ||
    fail "compile produced a binary for rejected source"
if grep -Fq "[Pass 2]" "$compile_reject_log"; then
    fail "rejected source reached code generation" "$compile_reject_log"
fi

ACCEPTED=(
    "raw_pointer_class_cast:raw pointer class cast: OK"
    "class_address_cast:class address cast: OK"
    "class_slot_address:class slot address: OK"
    "null_pointer_cast:null pointer cast: OK"
    "inside_unsafe:unsafe block: OK"
    "unsafe_fun:unsafe fun: OK"
    "safe_operations:safe operations: OK"
    "pointer_values:pointer values: OK"
    "safe_extern:safe extern: OK"
    "introspection:introspection: OK"
    "thread_local_globals:thread-local globals: OK"
)

for entry in "${ACCEPTED[@]}"; do
    name=${entry%%:*}
    expected=${entry#*:}
    source_path="$FIXTURES/valid/$name.seen"
    log="$WORK_DIR/accept-$name.log"
    binary="$WORK_DIR/accept-$name"

    run_compiler compile "$source_path" "$binary" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        >"$log" 2>&1 || fail "valid/$name.seen did not compile" "$log"
    if grep -Fq "E_UNSAFE_REQUIRED" "$log"; then
        fail "valid/$name.seen reported E_UNSAFE_REQUIRED" "$log"
    fi
    run_log="$WORK_DIR/run-$name.log"
    "$binary" >"$run_log" 2>&1 || fail "valid/$name.seen exited nonzero" "$run_log"
    grep -Fq "$expected" "$run_log" ||
        fail "valid/$name.seen did not print: $expected" "$run_log"
    if grep -Fq "SHARED:" "$run_log"; then
        fail "valid/$name.seen shared a thread-local global" "$run_log"
    fi
done

# No opt-out exists: the removed migration spellings are rejected outright.
for removed in --allow-unsafe-outside-blocks --unsafe-audit --safety=legacy; do
    removed_log="$WORK_DIR/removed.log"
    if run_compiler check "$FIXTURES/invalid/extern_c_call.seen" "$removed" \
        >"$removed_log" 2>&1; then
        fail "check accepted opt-out spelling $removed" "$removed_log"
    fi
done
marker_log="$WORK_DIR/marker.log"
{
    echo "@unsafe_module"
    cat "$FIXTURES/invalid/extern_c_call.seen"
} >"$WORK_DIR/marker.seen"
if run_compiler check "$WORK_DIR/marker.seen" >"$marker_log" 2>&1; then
    fail "a module-level marker switched the rule off" "$marker_log"
fi

# A program that only uses the standard library's safe API needs no `unsafe`.
cat >"$WORK_DIR/stdlib_user.seen" <<'SEEN'
import str.string.{StringBuilder}

fun main() r: Int {
    let builder: StringBuilder = StringBuilder.new()
    builder.append("stdlib ")
    builder.append("user")
    println(builder.toString())
    return 0
}
SEEN
stdlib_log="$WORK_DIR/stdlib-user.log"
run_compiler check "$WORK_DIR/stdlib_user.seen" >"$stdlib_log" 2>&1 ||
    fail "safe standard-library user was rejected" "$stdlib_log"
if grep -Fq "E_UNSAFE_REQUIRED" "$stdlib_log"; then
    fail "standard library reported E_UNSAFE_REQUIRED" "$stdlib_log"
fi

echo "PASS: unsafe enforcement (${#REJECTED[@]} rejected, ${#ACCEPTED[@]} accepted, no opt-out)"
