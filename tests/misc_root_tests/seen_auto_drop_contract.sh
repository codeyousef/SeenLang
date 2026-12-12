#!/usr/bin/env bash
# Automatic drop contract (FEL-3118, docs/design/memory-safety-model.md 3.2).
#
# Positive fixtures contain no manual free and must leave the allocator at
# its baseline after every round, in the fast and release profiles and under
# AddressSanitizer (a double free aborts there). Negative fixtures must be
# rejected with E_DROP_NOT_OWNER.
#
# While the temporary internal migration list exists, a compiler may still
# build these programs without automatic drop. The probe fixture reports
# which behaviour this compiler has; with drop off only compilation is
# checked, because the programs then leak exactly as they did before.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-auto-drop
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURES="$ROOT_DIR/tests/fixtures/class-destruction-accounting"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/auto-drop.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/auto-drop.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved auto-drop artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: automatic drop contract: $*" >&2
    exit 1
}

# The regression runner sets the internal old-style-test switch for every
# script; new memory-safety tests never run under it (design 8.3). The
# drop-off checks below set it explicitly.
run_compiler() {
    env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

BASE_FLAGS=(--frozen --target-cpu=x86-64 --jobs 1 --opt-jobs 1)
COMMON_FLAGS=(${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} "${BASE_FLAGS[@]}")

# name|source|expected PASS line
POSITIVE=(
    "locals|$ROOT_DIR/tests/memory/test_drop_locals.seen|PASS: automatic drop of locals, nested fields and arrays restores the baseline"
    "control-flow|$ROOT_DIR/tests/memory/test_drop_control_flow.seen|PASS: automatic drop runs on early return, break, continue and conditional moves"
    "moves|$ROOT_DIR/tests/memory/test_drop_moves.seen|PASS: automatic drop frees moved, reassigned, temporary and own values exactly once"
    "order|$ROOT_DIR/tests/memory/test_drop_order.seen|PASS: automatic drop order: drop(), fields, then locals in reverse"
    "accounting|$FIXTURES/auto_drop.seen|PASS: automatic drop restores class destruction accounting"
    "generics-options|$ROOT_DIR/tests/memory/test_drop_generics_options.seen|PASS: automatic drop of generic instances and Option values restores the baseline"
    "maps|$ROOT_DIR/tests/memory/test_drop_maps.seen|PASS: automatic drop of HashMap storage and values restores the baseline"
    "chain|$ROOT_DIR/tests/memory/test_drop_chain.seen|PASS: a 10-million-node list and a generic chain drop iteratively"
    "partial-moves|$ROOT_DIR/tests/memory/test_drop_partial_moves.seen|PASS: partial moves drop the remaining fields exactly once"
    "c-resource|$ROOT_DIR/tests/memory/test_drop_c_resource.seen|PASS: @c_resource destructors run exactly once under automatic drop"
    "collections|$ROOT_DIR/tests/memory/test_drop_collections.seen|PASS: automatic drop of Vec, BTreeMap, LinkedList, Map and consumed elements restores the baseline"
    "evaluated-once|$ROOT_DIR/tests/codegen/test_argument_evaluated_once.seen|PASS: every call argument is evaluated exactly once"
    "option-literals|$ROOT_DIR/tests/codegen/test_option_literal_fields.seen|PASS: struct literals box T? fields"
    "take-replace-swap|$ROOT_DIR/tests/memory/test_drop_take_replace_swap.seen|PASS: take, replace and swap hand values on and drop each exactly once"
    "take-beside-method|$ROOT_DIR/tests/memory/test_take_beside_method.seen|PASS: take, replace and swap are not captured by same-named methods"
    "cast-address-read|$ROOT_DIR/tests/memory/test_cast_address_read.seen|PASS: casting a class handle to an integer reads its address without moving it"
    "option-structural-payload|$ROOT_DIR/tests/memory/test_option_structural_payload.seen|PASS: Option specializes structural payloads"
    "narrowed-payload-move|$ROOT_DIR/tests/memory/test_narrowed_payload_move.seen|PASS: narrowed T? locals move their payload and release the box once"
    "linkable|$ROOT_DIR/tests/memory/test_drop_linkable.seen|PASS: @linkable objects drop their fields and release through the link allocator"
    "partial-move-paths|$ROOT_DIR/tests/memory/test_partial_move_paths.seen|PASS: partially moved values drop only the fields still there"
    "self-assignment|$ROOT_DIR/tests/memory/test_self_assignment.seen|PASS: writing a place back into itself keeps the object"
    "owned-receiver|$ROOT_DIR/tests/memory/test_owned_receiver_drop.seen|PASS: methods that consume their receiver own it; callers give it up"
    "link-tree|$ROOT_DIR/tests/memory/test_link_tree.seen|PASS"
    "explicit-free|$ROOT_DIR/tests/memory/test_explicit_free_consumes.seen|PASS: explicit frees consume the owner; drop frees what is left"
    "borrowed-result|$ROOT_DIR/tests/memory/test_borrowed_result_rooted.seen|PASS: borrowed results are never dropped by the caller"
    "array-relocation|$ROOT_DIR/tests/memory/test_array_relocation.seen|PASS: Array insert, remove, swap, truncate, reserve, clear and drain keep every element exactly once"
    "generic-conventions|$ROOT_DIR/tests/codegen/test_generic_param_conventions.seen|PASS: convention words on generic parameters are not part of the type"
    "conventions|$ROOT_DIR/tests/codegen/test_param_convention_field_access.seen|PASS: fields are read and written correctly through own, move, borrow and ref parameters"
    "runtime-strings|$ROOT_DIR/tests/memory/test_runtime_string_results.seen|PASS: runtime-built strings are owned in the active string layout"
    "coalesce-flag|$ROOT_DIR/tests/memory/test_drop_coalesce_flag.seen|PASS: coalesce bindings drop their fallback exactly when that arm ran"
    "native-builder|$ROOT_DIR/compiler_seen/tests/native_builder_owner.seen|PASS: native StringBuilder owners are dropped without str.string in the graph"
    "temporary-free|$ROOT_DIR/tests/memory/test_temporary_free.seen|PASS: explicit free of a temporary frees the whole value"
    "native-map|$ROOT_DIR/compiler_seen/tests/native_map_owner.seen|PASS: native Map factory owners are dropped without collections.map in the graph"
)

PROBE_LOG="$WORK_DIR/probe.log"
run_compiler compile "$FIXTURES/drop_probe.seen" "$WORK_DIR/drop-probe" \
    --fast "${COMMON_FLAGS[@]}" >"$PROBE_LOG" 2>&1 ||
    fail "the drop probe does not compile (see $PROBE_LOG)"
timeout --foreground --kill-after=5s 60s "$WORK_DIR/drop-probe" \
    >>"$PROBE_LOG" 2>&1 || fail "the drop probe did not run"
DROP_MODE=off
if grep -Fxq 'DROP_MODE=on' "$PROBE_LOG"; then
    DROP_MODE=on
elif ! grep -Fxq 'DROP_MODE=off' "$PROBE_LOG"; then
    fail "the drop probe printed no mode"
fi

compile_fixture() {
    local name=$1 source=$2 profile=$3
    local output="$WORK_DIR/$name-$profile"
    local log="$WORK_DIR/$name-$profile.log"
    # A cache hit emits no module IR; the IR assertions need fresh codegen.
    local flags=(--no-cache "${BASE_FLAGS[@]}"
        --emit-module-ir-dir "$WORK_DIR/ir-$name-$profile")
    if [ "$profile" = release ]; then
        flags+=(--release --lto=thin)
    else
        flags+=(--fast)
    fi
    run_compiler compile "$source" "$output" "${flags[@]}" >"$log" 2>&1 ||
        fail "$name does not compile in the $profile profile (see $log)"
}

run_fixture() {
    local name=$1 profile=$2 expected=$3
    local log="$WORK_DIR/$name-$profile.log"
    timeout --foreground --kill-after=5s 120s "$WORK_DIR/$name-$profile" \
        >>"$log" 2>&1 || fail "$name failed in the $profile profile (see $log)"
    grep -Fq "$expected" "$log" ||
        fail "$name printed no PASS line in the $profile profile"
}

# Argument evaluation and T? literal layout do not depend on drop mode: they
# must hold for every program, so they always run with drop off as well.
for always in "evaluated-once|$ROOT_DIR/tests/codegen/test_argument_evaluated_once.seen|PASS: every call argument is evaluated exactly once" \
    "option-literals|$ROOT_DIR/tests/codegen/test_option_literal_fields.seen|PASS: struct literals box T? fields"; do
    IFS='|' read -r name source expected <<<"$always"
    log="$WORK_DIR/$name-dropoff.log"
    SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" compile "$source" \
        "$WORK_DIR/$name-dropoff" --fast "${COMMON_FLAGS[@]}" >"$log" 2>&1 ||
        fail "$name does not compile with drop off (see $log)"
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$name-dropoff" \
        >>"$log" 2>&1 || fail "$name failed with drop off (see $log)"
    grep -Fq "$expected" "$log" ||
        fail "$name printed no PASS line with drop off"
done

# Codegen fixes that must hold in both modes: the old-style test switch (no
# inference, drop off) and the default rules. Each fixture compiles, runs and
# prints its PASS line in both.
ACCEPT="$ROOT_DIR/tests/fixtures/codegen-accept"
BOTH_MODES=(
    "typed-callback|$ACCEPT/typed_callback.seen|PASS: typed callbacks keep their declared conventions"
    "link-methods|$ACCEPT/link_methods.seen|PASS: Link methods lower for inferred link targets"
    "if-let-nullable|$ACCEPT/if_let_nullable.seen|PASS: if let tests the Option box and binds its payload"
    "nullable-array-push|$ACCEPT/nullable_array_push.seen|PASS: Array<T?> push stores Option boxes"
    "generic-nullable-array|$ACCEPT/generic_nullable_array.seen|PASS: generic Array<T?> fields box every pushed value"
    "generic-extern|$ACCEPT/generic_extern.seen|PASS: generic externs keep their plain C symbol in specialized bodies"
    "cast-views|$ACCEPT/cast_views.seen|PASS: casts to class handles are views and let fields borrow"
    "take-into-some|$ACCEPT/take_into_some.seen|PASS: take then intoSome returns the stored payload"
    "dyn-return|$ACCEPT/dyn_return.seen|PASS: dyn Trait returns box their concrete class"
    "closure-capture|$ACCEPT/closure_capture.seen|PASS: closures capture enclosing locals by reference"
    "try-error-result|$ROOT_DIR/tests/memory/test_try_error_releases_result.seen|PASS: a failed ? releases the source and the propagated Result exactly once"
)
# Also run under AddressSanitizer with leak detection.
BOTH_MODES_ASAN=(
    "nullable-view-header|$ACCEPT/nullable_view_header.seen|PASS: narrowed nullable views read their payload members"
    "generic-take-chain|$ACCEPT/generic_take_chain.seen|PASS: take on a narrowed nullable field takes the stored payload"
    "nullable-early-return-scalar|$ACCEPT/nullable_early_return_scalar.seen|PASS: early-return narrowing reads the payload's scalar field"
    "move-inferred-conventions|$ACCEPT/move_inferred_conventions.seen|PASS: @move values passed to inferred borrow and ref parameters stay with the caller"
    "generic-callbacks|$ACCEPT/generic_callbacks.seen|PASS: generic functions take function values per instantiation"
)
BOTH_MODES+=("${BOTH_MODES_ASAN[@]}")
# Default rules only (old-style programs drop nothing), under AddressSanitizer:
# escaping closures own their environment and drop each capture once.
DEFAULT_ASAN=(
    "closure-owned|$ACCEPT/closure_owned.seen|PASS: escaping closures own their captures and drop them once"
)
for entry in "${BOTH_MODES[@]}"; do
    IFS='|' read -r name source expected <<<"$entry"
    for mode in old-style default; do
        log="$WORK_DIR/$name-$mode.log"
        if [ "$mode" = old-style ]; then
            SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" compile \
                "$source" "$WORK_DIR/$name-$mode" --fast "${COMMON_FLAGS[@]}" \
                >"$log" 2>&1 || fail "$name does not compile in $mode mode (see $log)"
        else
            run_compiler compile "$source" "$WORK_DIR/$name-$mode" --fast \
                "${COMMON_FLAGS[@]}" >"$log" 2>&1 ||
                fail "$name does not compile in $mode mode (see $log)"
        fi
        timeout --foreground --kill-after=5s 60s "$WORK_DIR/$name-$mode" \
            >>"$log" 2>&1 || fail "$name failed in $mode mode (see $log)"
        grep -Fq "$expected" "$log" ||
            fail "$name printed no PASS line in $mode mode"
    done
done

# Old-style programs release nothing automatically, so the leak check runs
# with the default rules only.
for entry in "${BOTH_MODES_ASAN[@]}" "${DEFAULT_ASAN[@]}"; do
    IFS='|' read -r name source expected <<<"$entry"
    log="$WORK_DIR/$name-default-asan.log"
    run_compiler compile "$source" "$WORK_DIR/$name-default-asan" --fast \
        --sanitize=address "${COMMON_FLAGS[@]}" >"$log" 2>&1 ||
        fail "$name does not compile under AddressSanitizer (see $log)"
    timeout --foreground --kill-after=5s 180s \
        bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
            --compile-log "$log" -- "$WORK_DIR/$name-default-asan" \
            >>"$log" 2>&1 ||
        fail "$name failed under AddressSanitizer (see $log)"
    grep -Fq "$expected" "$log" ||
        fail "$name printed no PASS line under AddressSanitizer"
done

# Generic functions, methods and classes taking function values over their
# type parameters print exactly their expected lines in every build above:
# old-style, default rules and AddressSanitizer with leak detection.
expected="$WORK_DIR/generic-callbacks.expected"
sed -n 's|^// EXPECT-OUTPUT: ||p' "$ACCEPT/generic_callbacks.seen" >"$expected"
[ -s "$expected" ] || fail "generic_callbacks.seen has no EXPECT-OUTPUT lines"
for build in old-style default; do
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/generic-callbacks-$build" \
        >"$WORK_DIR/generic-callbacks-$build.out" 2>&1 ||
        fail "generic-callbacks failed in $build mode (see $WORK_DIR/generic-callbacks-$build.out)"
    cmp -s "$expected" "$WORK_DIR/generic-callbacks-$build.out" ||
        { diff "$expected" "$WORK_DIR/generic-callbacks-$build.out" >&2 || true
            fail "generic-callbacks output differs in $build mode"; }
done
timeout --foreground --kill-after=5s 180s \
    bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
        --compile-log "$WORK_DIR/generic-callbacks-default-asan.log" -- \
        "$WORK_DIR/generic-callbacks-default-asan" \
        >"$WORK_DIR/generic-callbacks-asan.out" 2>"$WORK_DIR/generic-callbacks-asan.err" ||
    fail "generic-callbacks failed under AddressSanitizer (see $WORK_DIR/generic-callbacks-asan.err)"
cmp -s "$expected" "$WORK_DIR/generic-callbacks-asan.out" ||
    { diff "$expected" "$WORK_DIR/generic-callbacks-asan.out" >&2 || true
        fail "generic-callbacks output differs under AddressSanitizer"; }

# A capturing closure passed directly to a borrowing Seen parameter keeps its
# environment in the frame; bound, stored, returned or passed to `own` it owns
# a heap environment (closure-owned above). A C callback and a raw pointer
# cast cannot carry an environment at all: the reference check rejects them,
# and old-style code still reaches the lowering guard.
for fixture in closure_capture_extern closure_capture_cast; do
    log="$WORK_DIR/invalid-$fixture.check.log"
    if run_compiler check "$ACCEPT/invalid/$fixture.seen" >"$log" 2>&1; then
        fail "$fixture was accepted by the reference check"
    fi
    grep -Fq 'E_BORROW_ESCAPES' "$log" || fail "$fixture missed its capture loan (see $log)"
    log="$WORK_DIR/invalid-$fixture.old-style.log"
    if SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" \
        compile "$ACCEPT/invalid/$fixture.seen" "$WORK_DIR/invalid-$fixture" \
        --fast "${COMMON_FLAGS[@]}" >"$log" 2>&1; then
        fail "$fixture was accepted by old-style lowering"
    fi
    grep -Fq 'E_FUNCTION_VALUE_ABI' "$log" || fail "$fixture missed its ABI diagnostic (see $log)"
done

# Reading or writing a field the class does not declare is E_UNKNOWN_FIELD in
# both modes (it used to compile to a read of an unrelated slot).
for fixture in unknown_field unknown_field_write; do
    for mode in old-style default; do
        log="$WORK_DIR/invalid-$fixture-$mode.log"
        if [ "$mode" = old-style ]; then
            if SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" \
                compile "$ACCEPT/invalid/$fixture.seen" "$WORK_DIR/invalid-$fixture" \
                --fast "${COMMON_FLAGS[@]}" >"$log" 2>&1; then
                fail "$fixture was accepted in $mode mode"
            fi
        elif run_compiler compile "$ACCEPT/invalid/$fixture.seen" \
            "$WORK_DIR/invalid-$fixture" --fast "${COMMON_FLAGS[@]}" \
            >"$log" 2>&1; then
            fail "$fixture was accepted in $mode mode"
        fi
        grep -Fq 'E_UNKNOWN_FIELD' "$log" ||
            fail "$fixture was rejected without E_UNKNOWN_FIELD in $mode mode (see $log)"
    done
done

# A @move value moves only into a parameter whose convention is own; one
# written without a word that stores its argument is inferred own, so a later
# use is E_OWNERSHIP_USE_AFTER_MOVE (inferred borrow and ref parameters leave
# it with the caller: move-inferred-conventions above).
log="$WORK_DIR/invalid-move_inferred_own.log"
if run_compiler compile "$ACCEPT/invalid/move_inferred_own.seen" \
    "$WORK_DIR/invalid-move_inferred_own" --fast "${COMMON_FLAGS[@]}" \
    >"$log" 2>&1; then
    fail "move_inferred_own was accepted"
fi
grep -Fq 'E_OWNERSHIP_USE_AFTER_MOVE' "$log" ||
    fail "move_inferred_own was rejected without E_OWNERSHIP_USE_AFTER_MOVE (see $log)"

if [ "$DROP_MODE" = off ]; then
    for entry in "${POSITIVE[@]}"; do
        IFS='|' read -r name source expected <<<"$entry"
        compile_fixture "$name" "$source" fast
    done
    echo "PASS: automatic drop contract (this compiler builds these programs with drop off: compile-only)"
    exit 0
fi

for entry in "${POSITIVE[@]}"; do
    IFS='|' read -r name source expected <<<"$entry"
    for profile in fast release; do
        compile_fixture "$name" "$source" "$profile"
        run_fixture "$name" "$profile" "$expected"
    done

    asan_log="$WORK_DIR/$name-asan.log"
    run_compiler compile "$source" "$WORK_DIR/$name-asan" --fast \
        --sanitize=address "${COMMON_FLAGS[@]}" >"$asan_log" 2>&1 ||
        fail "$name does not compile under AddressSanitizer (see $asan_log)"
    timeout --foreground --kill-after=5s 180s \
        bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
            --compile-log "$asan_log" -- "$WORK_DIR/$name-asan" \
            >>"$asan_log" 2>&1 ||
        fail "$name failed under AddressSanitizer (see $asan_log)"
    grep -Fq "$expected" "$asan_log" ||
        fail "$name printed no PASS line under AddressSanitizer"
done

# @linkable objects dropped on every path (scope exit, reassignment, array
# element, field) release through seen_link_free: their links go stale and
# a stale dereference traps with link.stale, never a libc free error.
STALE_SOURCE="$ROOT_DIR/tests/memory/test_stale_link_after_drop.seen"
for profile in fast release; do
    stale_bin="$WORK_DIR/stale-trap-$profile"
    stale_log="$WORK_DIR/stale-trap-$profile.log"
    stale_flags=("${COMMON_FLAGS[@]}")
    case "$profile" in
        fast) stale_flags+=(--fast) ;;
        release) stale_flags+=(--release --lto=thin) ;;
    esac
    run_compiler compile "$STALE_SOURCE" "$stale_bin" "${stale_flags[@]}" \
        >"$stale_log" 2>&1 ||
        fail "the stale-link trap test does not compile ($profile, see $stale_log)"
    if timeout --foreground --kill-after=5s 60s "$stale_bin" \
        >>"$stale_log" 2>&1; then
        fail "a stale link dereference after drop did not trap ($profile)"
    fi
    grep -Fq 'STALE-LINKS: every drop path released through the link allocator' \
        "$stale_log" ||
        fail "a drop path did not release a @linkable object ($profile, see $stale_log)"
    grep -Fq 'PANIC: link.stale' "$stale_log" ||
        fail "the stale dereference did not trap with link.stale ($profile, see $stale_log)"
    if grep -Eq 'free\(\): invalid|double free|AddressSanitizer: (attempting|heap-use)' \
        "$stale_log"; then
        fail "dropping a @linkable object corrupted the heap ($profile, see $stale_log)"
    fi
done

# The generated code frees through glue and the accounted runtime entry
# points, never through libc free.
RELEASE_IR="$WORK_DIR/release.ll"
find "$WORK_DIR" -maxdepth 2 -type f -path '*/ir-*-release/*.ll' -print0 |
    sort -z | xargs -0 cat >"$RELEASE_IR"
grep -Fq '.__drop"(i64 %h)' "$RELEASE_IR" ||
    fail "no drop glue was emitted"
# Physical allocation and release now share LLVM-derived size/alignment.
# Check the exact large-class body and its data flow, not an unrelated free.
python3 - "$RELEASE_IR" <<'PY_IR' ||
import re
import sys
text = open(sys.argv[1], encoding="utf-8").read()
match = re.search(r'define[^\n]*@"LargeAccountedValue\.__region_drop"\(i64 %h\)[^{]*\{\n(.*?)\n\}', text, re.S)
assert match, "large-class destruction body missing"
body = match.group(1)
layout = "{ " + ", ".join(["i64"] * 11) + " }"
assert "getelementptr " + layout + ", ptr null, i32 1" in body
assert "getelementptr { i8, " + layout + " }, ptr null, i32 0, i32 1" in body
assert re.search(r"call void @seen_inline_storage_free\(ptr %[^,]+, i64 %[^,]+, i64 %[^)]+\)", body)
PY_IR
    fail "large-class destruction must release its exact LLVM layout and alignment"
if grep -Eq 'call void @free\(ptr %[^)]+\)' "$RELEASE_IR"; then
    fail "generated code still calls libc free"
fi

for fixture in free_borrow_parameter free_field free_borrow_binding; do
    log="$WORK_DIR/invalid-$fixture.log"
    if run_compiler compile "$FIXTURES/invalid/$fixture.seen" \
        "$WORK_DIR/invalid-$fixture" --fast "${COMMON_FLAGS[@]}" \
        >"$log" 2>&1; then
        fail "$fixture was accepted"
    fi
    grep -Fq 'E_DROP_NOT_OWNER' "$log" ||
        fail "$fixture was rejected without E_DROP_NOT_OWNER (see $log)"
    # The ownership checker reports it; codegen is only a backstop and must
    # never add a second report for the same statement.
    count=$(grep -c 'E_DROP_NOT_OWNER' "$log" || true)
    [ "$count" -eq 1 ] ||
        fail "$fixture reported E_DROP_NOT_OWNER $count times (see $log)"
done

# An explicit free (x.free(), or a method that frees its receiver) consumes
# the owner: a later use is E_OWNERSHIP_USE_AFTER_MOVE.
uaf_log="$WORK_DIR/invalid-use_after_free.log"
if run_compiler compile "$FIXTURES/invalid/use_after_free.seen" \
    "$WORK_DIR/invalid-use_after_free" --fast "${COMMON_FLAGS[@]}" \
    >"$uaf_log" 2>&1; then
    fail "use_after_free was accepted"
fi
[ "$(grep -c 'E_OWNERSHIP_USE_AFTER_MOVE' "$uaf_log" || true)" -eq 2 ] ||
    fail "use_after_free did not report both uses after free (see $uaf_log)"

echo "PASS: automatic drop contract (locals, fields, arrays, exits, moves, temporaries, own parameters, order, E_DROP_NOT_OWNER)"
