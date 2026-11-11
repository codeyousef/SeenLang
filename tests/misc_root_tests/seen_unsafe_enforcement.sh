#!/usr/bin/env bash
# FEL-3116: raw pointer and foreign operations outside `unsafe` are compile
# errors (E_UNSAFE_REQUIRED) for user code; the same operations compile and
# run inside `unsafe` blocks, `unsafe fun` bodies and `@unsafe_module` files.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd -P)"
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
FIXTURES="$ROOT_DIR/tests/fixtures/fel-3116"

if [ -z "$ARTIFACT_ROOT" ] || [ ! -d "$ARTIFACT_ROOT" ] ||
    [ -L "$ARTIFACT_ROOT" ]; then
    echo "FAIL: SEEN_ARTIFACT_ROOT must name an existing project-local directory" >&2
    exit 1
fi
if [ ! -x "$COMPILER" ]; then
    echo "FAIL: compiler is not executable: $COMPILER" >&2
    exit 1
fi

run_compiler() {
    env -u SEEN_ALLOW_UNSAFE_OUTSIDE_BLOCKS -u SEEN_UNSAFE_AUDIT \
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
    "deref:3:raw pointer dereference (*)"
    "address_of:4:address-of (&)"
    "ptr_store:3:low-level intrinsic 'ptr_store_i32'"
    "ptr_deref:3:low-level intrinsic 'ptr_deref_i32'"
    "ptr_add:3:low-level intrinsic 'ptr_add'"
    "pointer_arithmetic:3:arithmetic on raw pointer 'p'"
    "pointer_index:3:indexing through raw pointer 'p'"
    "pointer_index_store:3:indexing through raw pointer 'p'"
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
    source_path="$FIXTURES/reject/$name.seen"
    log="$WORK_DIR/reject-$name.log"

    if run_compiler check "$source_path" >"$log" 2>&1; then
        fail "check accepted reject/$name.seen" "$log"
    fi
    grep -Fq "error[E_UNSAFE_REQUIRED]: $operation" "$log" ||
        fail "reject/$name.seen did not report: $operation" "$log"
    grep -Fq -- "--> $source_path:$line:" "$log" ||
        fail "reject/$name.seen did not report line $line" "$log"
    grep -Fq 'wrap it in an `unsafe` block' "$log" ||
        fail "reject/$name.seen diagnostic has no fix guidance" "$log"
    if grep -Fq "[OK] Check passed" "$log"; then
        fail "reject/$name.seen reported success" "$log"
    fi
done

# The gate is semantic: compile must stop before any code is generated.
compile_reject_log="$WORK_DIR/compile-reject.log"
if run_compiler compile "$FIXTURES/reject/extern_c_call.seen" \
    "$WORK_DIR/compile-reject" --fast --no-cache \
    >"$compile_reject_log" 2>&1; then
    fail "compile accepted reject/extern_c_call.seen" "$compile_reject_log"
fi
grep -Fq "error[E_UNSAFE_REQUIRED]" "$compile_reject_log" ||
    fail "compile did not report E_UNSAFE_REQUIRED" "$compile_reject_log"
[ ! -e "$WORK_DIR/compile-reject" ] ||
    fail "compile produced a binary for rejected source"
if grep -Fq "[Pass 2]" "$compile_reject_log"; then
    fail "rejected source reached code generation" "$compile_reject_log"
fi

ACCEPTED=(
    "inside_unsafe:unsafe block: OK"
    "unsafe_fun:unsafe fun: OK"
    "unsafe_module:unsafe module: OK"
    "safe_operations:safe operations: OK"
)

for entry in "${ACCEPTED[@]}"; do
    name=${entry%%:*}
    expected=${entry#*:}
    source_path="$FIXTURES/accept/$name.seen"
    log="$WORK_DIR/accept-$name.log"
    binary="$WORK_DIR/accept-$name"

    run_compiler compile "$source_path" "$binary" --fast --no-cache \
        >"$log" 2>&1 || fail "accept/$name.seen did not compile" "$log"
    if grep -Fq "E_UNSAFE_REQUIRED" "$log"; then
        fail "accept/$name.seen reported E_UNSAFE_REQUIRED" "$log"
    fi
    run_log="$WORK_DIR/run-$name.log"
    "$binary" >"$run_log" 2>&1 || fail "accept/$name.seen exited nonzero" "$run_log"
    grep -Fq "$expected" "$run_log" ||
        fail "accept/$name.seen did not print: $expected" "$run_log"
done

# Audit lists every site as a warning and does not fail.
audit_log="$WORK_DIR/audit.log"
run_compiler check "$FIXTURES/reject/after_unsafe_block.seen" --unsafe-audit \
    >"$audit_log" 2>&1 || fail "--unsafe-audit failed the check" "$audit_log"
grep -Fq "warning[E_UNSAFE_REQUIRED]: low-level intrinsic 'ptr_deref_i32'" \
    "$audit_log" || fail "--unsafe-audit did not list the site" "$audit_log"
grep -Fq -- "--> $FIXTURES/reject/after_unsafe_block.seen:8:" "$audit_log" ||
    fail "--unsafe-audit did not report the location" "$audit_log"
[ "$(grep -Fc "warning[E_UNSAFE_REQUIRED]" "$audit_log")" = "1" ] ||
    fail "--unsafe-audit reported operations inside the unsafe block" "$audit_log"

# The deprecated migration escape compiles legacy code and says so.
escape_log="$WORK_DIR/escape.log"
run_compiler compile "$FIXTURES/reject/extern_c_call.seen" \
    "$WORK_DIR/escape" --fast --no-cache --allow-unsafe-outside-blocks \
    >"$escape_log" 2>&1 || fail "migration escape did not compile" "$escape_log"
grep -Fq "warning[W_UNSAFE_ESCAPE_DEPRECATED]" "$escape_log" ||
    fail "migration escape did not warn that it is deprecated" "$escape_log"
grep -Fq "warning[W_UNSAFE_OUTSIDE_BLOCK]" "$escape_log" ||
    fail "migration escape did not count permitted operations" "$escape_log"
"$WORK_DIR/escape" >/dev/null 2>&1 || fail "escape-built binary exited nonzero"

# The trusted standard library still builds under the default rule: a user
# program that only uses its safe API needs no `unsafe` at all.
cat >"$WORK_DIR/stdlib_user.seen" <<'SEEN'
import str.string.{StringBuilder}

fun main() r: Int {
    let builder = StringBuilder.new()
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
    fail "standard library modules were checked as user code" "$stdlib_log"
fi

echo "PASS: unsafe enforcement (${#REJECTED[@]} rejected, ${#ACCEPTED[@]} accepted, audit, escape)"
