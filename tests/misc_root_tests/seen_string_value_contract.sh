#!/usr/bin/env bash
# Value-semantics strings (docs/design/safety-ergonomics.md E6, item I6).
#
# 1. The runtime header protocol, built with and without the strong
#    seen_string_rc_mode symbol, under AddressSanitizer and UBSan
#    (tests/compiler_regressions/seen_string_value_contract.c).
# 2. tests/memory/test_string_value.seen: copies, substrings, concatenation
#    in loops, arrays, class fields, maps, literals and copies on worker
#    threads, each round back at the allocator baseline, in the fast and
#    release profiles and under AddressSanitizer.
# 3. The same semantics written with Spanish keywords.
# While the temporary internal migration list exists, a compiler may build
# these programs without automatic drop (probe); then only compilation is
# checked, because strings then leak exactly as before.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-string-value
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/string-value.XXXXXX")"
RUNTIME_DIR="$ROOT_DIR/seen_runtime"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/string-value.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved string-value artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: string value contract: $*" >&2
    exit 1
}

# These programs follow all memory-safety rules: build them with the
# internal old-style-test switch off (the capped runner sets it).
run_compiler() {
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

# ---- 1. runtime ----
for rc in 1 0; do
    for sanitizer in address undefined; do
        label="runtime-rc$rc-$sanitizer"
        (
            set -x
            clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -pthread \
                -fsanitize="$sanitizer" -fno-sanitize-recover=all \
                -DSEEN_STRING_TEST_RC="$rc" -I "$RUNTIME_DIR" -c \
                "$ROOT_DIR/tests/compiler_regressions/seen_string_value_contract.c" \
                -o "$WORK_DIR/$label.o"
            clang -O1 -g -pthread -fsanitize="$sanitizer" \
                -fno-sanitize-recover=all "$WORK_DIR/$label.o" \
                "$RUNTIME_DIR/seen_runtime.c" "$RUNTIME_DIR/seen_region.c" \
                -o "$WORK_DIR/$label" -lm -ldl
        ) >"$WORK_DIR/$label.compile.log" 2>&1 ||
            fail "$label does not build (see $WORK_DIR/$label.compile.log)"
        if [ "$sanitizer" = address ]; then
            bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
                --compile-log "$WORK_DIR/$label.compile.log" -- \
                "$WORK_DIR/$label" >"$WORK_DIR/$label.log" 2>&1 ||
                fail "$label failed (see $WORK_DIR/$label.log)"
        else
            timeout --foreground --kill-after=5s 120s "$WORK_DIR/$label" \
                >"$WORK_DIR/$label.log" 2>&1 ||
                fail "$label failed (see $WORK_DIR/$label.log)"
        fi
        grep -q '^PASS: string value runtime contract' "$WORK_DIR/$label.log" ||
            fail "$label printed no PASS line"
    done
done

# ---- 2/3. programs ----
BASE_FLAGS=(--frozen --target-cpu=x86-64 --jobs 1 --opt-jobs 1)
COMMON_FLAGS=(${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} "${BASE_FLAGS[@]}")
MEMORY_TEST="$ROOT_DIR/tests/memory/test_string_value.seen"
MEMORY_PASS="PASS: value strings copy, share and free exactly once"
SPANISH_TEST="$ROOT_DIR/tests/fixtures/string-value/test_string_value_es.seen"
PROBE="$ROOT_DIR/tests/fixtures/class-destruction-accounting/drop_probe.seen"

run_compiler compile "$PROBE" "$WORK_DIR/probe" --fast "${COMMON_FLAGS[@]}" \
    >"$WORK_DIR/probe.log" 2>&1 || fail "the drop probe does not compile"
"$WORK_DIR/probe" >>"$WORK_DIR/probe.log" 2>&1 || fail "the drop probe failed"
DROP_MODE=off
grep -Fxq 'DROP_MODE=on' "$WORK_DIR/probe.log" && DROP_MODE=on

compile_program() {
    local name=$1 source=$2 profile=$3
    shift 3
    # A cache hit emits no module IR; the IR assertions need fresh codegen.
    local flags=(--no-cache "${BASE_FLAGS[@]}" "$@"
        --emit-module-ir-dir "$WORK_DIR/ir-$name-$profile")
    if [ "$profile" = release ]; then
        flags+=(--release --lto=thin)
    else
        flags+=(--fast)
    fi
    run_compiler compile "$source" "$WORK_DIR/$name-$profile" "${flags[@]}" \
        >"$WORK_DIR/$name-$profile.log" 2>&1 ||
        fail "$name does not compile ($profile, see $WORK_DIR/$name-$profile.log)"
}

run_program() {
    local name=$1 profile=$2 expected=$3
    timeout --foreground --kill-after=5s 120s "$WORK_DIR/$name-$profile" \
        >>"$WORK_DIR/$name-$profile.log" 2>&1 ||
        fail "$name failed ($profile, see $WORK_DIR/$name-$profile.log)"
    grep -Fq "$expected" "$WORK_DIR/$name-$profile.log" ||
        fail "$name printed no PASS line ($profile)"
}

if [ "$DROP_MODE" = off ]; then
    compile_program memory "$MEMORY_TEST" fast
    compile_program spanish "$SPANISH_TEST" fast --language es
    echo "PASS: string value contract (runtime; programs compile-only: this compiler builds them with drop off)"
    exit 0
fi

for profile in fast release; do
    compile_program memory "$MEMORY_TEST" "$profile"
    run_program memory "$profile" "$MEMORY_PASS"
    compile_program spanish "$SPANISH_TEST" "$profile" --language es
    run_program spanish "$profile" "EXITO: cadenas con semantica de valor"
done

asan_log="$WORK_DIR/memory-asan.log"
run_compiler compile "$MEMORY_TEST" "$WORK_DIR/memory-asan" --fast \
    --sanitize=address "${COMMON_FLAGS[@]}" >"$asan_log" 2>&1 ||
    fail "the memory test does not compile under AddressSanitizer"
timeout --foreground --kill-after=5s 300s bash "$ASAN_RUNNER" \
    --target-root "$WORK_DIR" --compile-log "$asan_log" -- \
    "$WORK_DIR/memory-asan" >>"$asan_log" 2>&1 ||
    fail "the memory test failed under AddressSanitizer (see $asan_log)"
grep -Fq "$MEMORY_PASS" "$asan_log" ||
    fail "no PASS line under AddressSanitizer"

# Strings in maps (not under LeakSanitizer: maps have no destructor yet).
compile_program map "$ROOT_DIR/tests/fixtures/string-value/map_values.seen" fast
run_program map fast "PASS: map values are copies and overwrites release the old value"

# A String local passed to an owning parameter at its last use moves its
# count; loop-carried, later, one-branch and captured uses copy.
LAST_USE_TEST="$ROOT_DIR/tests/fixtures/string-value/last_use_owning_argument.seen"
LAST_USE_PASS="PASS: last-use String arguments move their count; later, loop and captured uses copy"
compile_program last-use "$LAST_USE_TEST" fast
run_program last-use fast "$LAST_USE_PASS"
grep -Fq 'last use: the owning parameter takes this count' \
    "$WORK_DIR"/ir-last-use-fast/*.ll || fail "no last-use String count transfer in the IR"
last_use_asan_log="$WORK_DIR/last-use-asan.log"
run_compiler compile "$LAST_USE_TEST" "$WORK_DIR/last-use-asan" --fast \
    --sanitize=address "${COMMON_FLAGS[@]}" >"$last_use_asan_log" 2>&1 ||
    fail "the last-use test does not compile under AddressSanitizer"
timeout --foreground --kill-after=5s 300s bash "$ASAN_RUNNER" \
    --target-root "$WORK_DIR" --compile-log "$last_use_asan_log" -- \
    "$WORK_DIR/last-use-asan" >>"$last_use_asan_log" 2>&1 ||
    fail "the last-use test failed under AddressSanitizer (see $last_use_asan_log)"
grep -Fq "$LAST_USE_PASS" "$last_use_asan_log" ||
    fail "no last-use PASS line under AddressSanitizer"

# StringBuilder.view(): prints, passes and copies the builder's text.
compile_program view "$ROOT_DIR/tests/fixtures/string-value/builder_view.seen" fast
run_program view fast "PASS: StringBuilder.view() prints and copies the builder's text"
grep -Fxq "view-7" "$WORK_DIR/view-fast.log" || fail "view() printed the wrong text"

# clone(): values copy, owned objects are rejected in plain words.
CLONE_TEST="$ROOT_DIR/tests/fixtures/string-value/clone_values.seen"
compile_program clone "$CLONE_TEST" fast
run_program clone fast "PASS: clone copies strings and arrays of values (leaked 0)"
for source in "$ROOT_DIR"/tests/fixtures/string-value/invalid/*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/invalid-$name.log"
    if run_compiler compile "$source" "$WORK_DIR/invalid-$name" --fast \
        "${COMMON_FLAGS[@]}" >"$log" 2>&1; then
        fail "$name was accepted"
    fi
    while IFS= read -r code; do
        grep -Fq "error[$code]" "$log" || fail "$name: expected $code (see $log)"
    done < <(sed -n 's|^// EXPECT: ||p' "$source")
    while IFS= read -r text; do
        grep -Fq -- "$text" "$log" || fail "$name: expected text '$text'"
    done < <(sed -n 's|^// EXPECT-TEXT: ||p' "$source")
done

# Generated code: headered literals and the runtime rc switch.
IR="$WORK_DIR/release.ll"
find "$WORK_DIR/ir-memory-release" -type f -name '*.ll' -print0 |
    sort -z | xargs -0 cat >"$IR"
grep -Fq 'call void @seen_string_rc_enable()' "$IR" ||
    fail "the program does not switch the runtime to headered strings"
grep -Eq '^@[^ ]+ = private unnamed_addr constant <.* <\{ i64 -9223372036854775808, ' "$IR" ||
    fail "string literals carry no static header"

echo "PASS: string value contract (runtime header protocol, copies, substrings, concatenation, arrays, fields, maps, literals, threads, Spanish keywords; fast, release and ASan)"
