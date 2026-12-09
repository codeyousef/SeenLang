#!/usr/bin/env bash
# Impl methods are keyed by (target, trait, name). One trait implemented by
# two classes, and two traits implemented by one class with a shared method
# name, each reach the right body; a direct call that two trait
# implementations could answer is E_METHOD_AMBIGUOUS.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen-dev}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-impl-method-keying
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- \
        bash "$0" "$@"
fi
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ARTIFACT_ROOT="$SEEN_ARTIFACT_ROOT"
FIXTURES="$ROOT_DIR/tests/fixtures/impl-keying"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
export SEEN_DATA_PATH="$ROOT_DIR/languages"

if [ -z "$ARTIFACT_ROOT" ] || [ ! -d "$ARTIFACT_ROOT" ] ||
    [ -L "$ARTIFACT_ROOT" ]; then
    echo "FAIL: SEEN_ARTIFACT_ROOT must name an existing project-local directory" >&2
    exit 1
fi

# New-style code: every rule applies.
run_compiler() {
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 timeout --foreground --kill-after=10s 900s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

WORK_DIR="$(mktemp -d "$ARTIFACT_ROOT/impl-method-keying.XXXXXX")"
cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$ARTIFACT_ROOT"/impl-method-keying.*)
            if [ "$status" -eq 0 ] && [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ]; then
                rm -rf -- "$WORK_DIR" || true
            fi
            ;;
    esac
    return "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: impl method keying: $1" >&2
    if [ "$#" -gt 1 ] && [ -f "$2" ]; then
        tail -n 60 "$2" >&2 || true
    fi
    exit 1
}

for source in "$FIXTURES"/valid/*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/$name.compile.log"
    run_compiler compile "$source" "$WORK_DIR/$name" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        --jobs 1 --opt-jobs 1 >"$log" 2>&1 || fail "$name did not compile" "$log"
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$name" \
        >"$WORK_DIR/$name.out" 2>&1 || fail "$name failed at run time" "$WORK_DIR/$name.out"
    expected="$(sed -n 's|^// OUTPUT: ||p' "$source" | head -n 1)"
    grep -Fxq -- "$expected" "$WORK_DIR/$name.out" ||
        fail "$name: expected output '$expected'" "$WORK_DIR/$name.out"
done

for source in "$FIXTURES"/invalid/*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/$name.check.log"
    if run_compiler check "$source" >"$log" 2>&1; then
        fail "check accepted invalid/$name.seen" "$log"
    fi
    while IFS= read -r code; do
        sed -E 's/\x1b\[[0-9;]*m//g' "$log" | grep -Fq "error[$code]" ||
            fail "invalid/$name.seen did not report $code" "$log"
    done < <(sed -n 's|^// EXPECT: ||p' "$source")
done

echo "PASS: impl method keying contract"
