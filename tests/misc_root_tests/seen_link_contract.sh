#!/usr/bin/env bash
# FEL-3126: links. `Link<T>` values refer to `@linkable` objects, can be
# copied and stored freely, and are checked at every use.
#
# Positive programs (tests/memory/test_link_*.seen and the link ports of the
# safety corpus) must compile, run and print their expected checksum. A use
# of a link after its target was freed must stop the program with
# `link.stale`, and freeing or mutating a borrowed target with
# `link.borrowed`; the same programs built with the address sanitizer must
# stop the same way without a sanitizer report. Misuse the compiler can see
# is a compile error (E_LINK_TARGET, E_LINK_SEND, E_LINK_NOT_OWNER,
# E_LINK_INTERNAL).
#
# SEEN_LINK_CONTRACT_SCOPE=quick runs the positive tests, the compile errors
# and one panic of each kind; the default runs everything.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-link-contract
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
# The link tests follow the full memory-safety rules (ownership, borrows,
# automatic drop): run them with every rule on, not under the temporary
# unmigrated-test switch the shared runners set for older suites.
unset SEEN_INTERNAL_UNMIGRATED_TESTS
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
TESTS="$ROOT_DIR/tests/memory"
FIXTURES="$ROOT_DIR/tests/fixtures/safety-link"
RUN_SCOPE="${SEEN_LINK_CONTRACT_SCOPE:-full}"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/link-contract.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/link-contract.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved link-contract artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: FEL-3126 links: $*" >&2
    exit 1
}

# compile <source> <output-tag> [compiler flags...]
compile() {
    local source=$1 tag=$2
    shift 2
    if ! timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" compile "$source" \
        "$WORK_DIR/$tag" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} "$@" >"$WORK_DIR/$tag.compile.log" 2>&1; then
        tail -n 60 "$WORK_DIR/$tag.compile.log" >&2
        fail "$source did not compile ($*)"
    fi
}

# run <output-tag>: records stdout, stderr and the exit status.
run() {
    local tag=$1 status=0
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$tag" \
        >"$WORK_DIR/$tag.out" 2>"$WORK_DIR/$tag.err" || status=$?
    echo "$status" >"$WORK_DIR/$tag.status"
}

# run_asan <output-tag>: as run, inside the sanitizer runner that grants the
# shadow address space ASan needs under the hard memory scope.
run_asan() {
    local tag=$1 status=0
    timeout --foreground --kill-after=5s 120s \
        bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
        --target-root "$WORK_DIR" --compile-log "$WORK_DIR/$tag.compile.log" \
        -- "$WORK_DIR/$tag" >"$WORK_DIR/$tag.out" 2>"$WORK_DIR/$tag.err" ||
        status=$?
    echo "$status" >"$WORK_DIR/$tag.status"
}

# expect_pass <output-tag> <line>: exit 0 and the exact output line.
expect_pass() {
    local tag=$1 line=$2 status
    status=$(cat "$WORK_DIR/$tag.status")
    [ "$status" -eq 0 ] ||
        { cat "$WORK_DIR/$tag.out" "$WORK_DIR/$tag.err" >&2
          fail "$tag: exit status $status"; }
    grep -Fxq -- "$line" "$WORK_DIR/$tag.out" ||
        { cat "$WORK_DIR/$tag.out" "$WORK_DIR/$tag.err" >&2
          fail "$tag: missing output line: $line"; }
}

# expect_panic <output-tag> <code>: reached the marker, stopped with the
# panic, never continued, and no sanitizer had anything to say.
expect_panic() {
    local tag=$1 code=$2 status
    status=$(cat "$WORK_DIR/$tag.status")
    grep -q -- "^before" "$WORK_DIR/$tag.out" ||
        { cat "$WORK_DIR/$tag.out" "$WORK_DIR/$tag.err" >&2
          fail "$tag: did not reach the access under test"; }
    if grep -q -- "^after" "$WORK_DIR/$tag.out"; then
        cat "$WORK_DIR/$tag.out" >&2
        fail "$tag: continued past the $code panic"
    fi
    grep -Fq -- "PANIC: $code:" "$WORK_DIR/$tag.err" ||
        { cat "$WORK_DIR/$tag.out" "$WORK_DIR/$tag.err" >&2
          fail "$tag: expected PANIC: $code (exit $status)"; }
    if grep -Eq "AddressSanitizer|LeakSanitizer|runtime error:" \
        "$WORK_DIR/$tag.err"; then
        cat "$WORK_DIR/$tag.err" >&2
        fail "$tag: sanitizer report before the $code panic"
    fi
    [ "$status" -eq 134 ] || fail "$tag: expected abort status 134, got $status"
}

# --- Positive programs: compile, run, exact checksum ---------------------
positive() {
    local name=$1 line=$2
    shift 2
    compile "$TESTS/$name.seen" "$name" "$@"
    run "$name"
    expect_pass "$name" "$line"
    expect_pass "$name" "PASS"
}
positive test_link_list "checksum=9000894"
positive test_link_tree "checksum=328152 stale=15"
positive test_link_graph "checksum=7024949 staleRoads=4"
positive test_link_entities "checksum=3112421"
positive test_link_observer "checksum=1998291"
positive test_link_std_list "checksum=1273525"
positive test_link_simd "checksum=1280"
positive test_link_wide "checksum=136136"
positive test_link_nullable "checksum=277"
positive test_link_inferred "checksum=117720"
positive test_link_argument_registry "checksum=42"
positive test_link_nullable_unwrap "checksum=749"
# Arabic keywords and translated Link/link/isAlive names.
SEEN_DATA_PATH="$ROOT_DIR/languages" positive test_link_list_ar "checksum=60606061" \
    --language ar

# --- Misuse the compiler can see ------------------------------------------
for fixture in "$FIXTURES"/invalid/*.seen; do
    name=$(basename "$fixture" .seen)
    code=$(sed -n '1s|^// EXPECT-ERROR: ||p' "$fixture")
    [ -n "$code" ] || fail "$name: missing EXPECT-ERROR header"
    log="$WORK_DIR/invalid-$name.log"
    if timeout --foreground --kill-after=10s 300s \
        bash "$ATTESTED_SEEN" "$COMPILER" check "$fixture" >"$log" 2>&1; then
        fail "$name was accepted"
    fi
    grep -Fq -- "$code" "$log" ||
        { tail -n 30 "$log" >&2; fail "$name: expected $code"; }
done

# --- Stale and borrowed targets stop the program --------------------------
panic_fixture() {
    local name=$1 code
    code=$(sed -n '1s|^// EXPECT-PANIC: ||p' "$FIXTURES/panic/$name.seen")
    [ -n "$code" ] || fail "$name: missing EXPECT-PANIC header"
    compile "$FIXTURES/panic/$name.seen" "panic-$name"
    run "panic-$name"
    expect_panic "panic-$name" "$code"
    if [ "$RUN_SCOPE" != quick ]; then
        compile "$FIXTURES/panic/$name.seen" "asan-$name" --sanitize address
        run_asan "asan-$name"
        expect_panic "asan-$name" "$code"
    fi
}
if [ "$RUN_SCOPE" = quick ]; then
    panic_fixture stale_read
    panic_fixture borrowed_free_in_call
else
    for fixture in "$FIXTURES"/panic/*.seen; do
        panic_fixture "$(basename "$fixture" .seen)"
    done
fi

# --- Link ports of the safety corpus --------------------------------------
if [ "$RUN_SCOPE" != quick ]; then
    for dir in "$FIXTURES"/corpus/*/; do
        name=$(basename "$dir")
        compile "$dir/main.seen" "corpus-$name"
        run "corpus-$name"
        expect_pass "corpus-$name" "$(cat "$dir/expected.txt")"
    done
fi

echo "PASS: links ($RUN_SCOPE)"
