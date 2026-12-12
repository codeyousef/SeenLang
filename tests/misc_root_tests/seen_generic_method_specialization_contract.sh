#!/usr/bin/env bash
# Generic method specialization: a generic method of a plain class whose body
# needs concrete types is copied per receiver class and type-argument set,
# and each call reaches its own copy. The fixture checks under the full rules
# and runs in the default and old-style modes. A generic method of a generic
# class is not specialized and stays a hard E_GENERIC_METHOD_SPECIALIZATION.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-generic-method-specialization
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
unset SEEN_INTERNAL_UNMIGRATED_TESTS
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
FIXTURES="$ROOT_DIR/tests/fixtures/generic-method-specialization"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/generic-method-specialization.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK" in
        "$SEEN_ARTIFACT_ROOT"/generic-method-specialization.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK" ] && [ ! -L "$WORK" ] && rm -rf -- "$WORK"
            else
                echo "Preserved generic method artifacts: $WORK" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT
fail() { echo "FAIL: generic method specialization: $*" >&2; exit 1; }

# name|fixture|expected PASS line. Both copies mutate a parameter through a
# method of the concrete class, so their conventions must match the template.
CASES=(
    "methods|$FIXTURES/method_copies.seen|PASS: generic methods are specialized per receiver class and type arguments"
    "functions|$FIXTURES/function_copy_mutates.seen|PASS: specialized generic copies keep the template's parameter conventions"
    "classes|$FIXTURES/class_method_mutates.seen|PASS: generic class methods keep their argument conventions"
)
for entry in "${CASES[@]}"; do
    IFS='|' read -r name source expected <<<"$entry"
    bash "$ATTESTED_SEEN" "$COMPILER" check "$source" >"$WORK/$name-check.log" 2>&1 ||
        { tail -n 40 "$WORK/$name-check.log" >&2; fail "$name fixture does not check"; }
    for mode in default old-style; do
        log="$WORK/$name-$mode.log"
        if [ "$mode" = old-style ]; then
            SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" compile \
                "$source" "$WORK/$name-$mode" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$log" 2>&1 ||
                { tail -n 40 "$log" >&2; fail "$name fixture does not compile in $mode mode"; }
        else
            bash "$ATTESTED_SEEN" "$COMPILER" compile "$source" "$WORK/$name-$mode" \
                --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$log" 2>&1 ||
                { tail -n 40 "$log" >&2; fail "$name fixture does not compile in $mode mode"; }
        fi
        timeout --foreground --kill-after=5s 60s "$WORK/$name-$mode" >>"$log" 2>&1 ||
            { tail -n 40 "$log" >&2; fail "$name fixture failed in $mode mode"; }
        grep -Fq "$expected" "$log" || fail "$name fixture printed no PASS line in $mode mode"
    done
done

# The second takes a function over its own type parameter: the checker
# rejects it at its declaration, before code generation could meet an open
# callback type.
for invalid in "$FIXTURES/invalid/generic_class_method.seen" \
    "$FIXTURES/invalid/generic_class_callback_method.seen"; do
    name="$(basename "$invalid" .seen)"
    if bash "$ATTESTED_SEEN" "$COMPILER" check "$invalid" >"$WORK/invalid-$name.log" 2>&1; then
        fail "$name: a generic method of a generic class was accepted"
    fi
    grep -Fq E_GENERIC_METHOD_SPECIALIZATION "$WORK/invalid-$name.log" ||
        { tail -n 40 "$WORK/invalid-$name.log" >&2; fail "$name: missing E_GENERIC_METHOD_SPECIALIZATION"; }
done
grep -Fq "generic_class_callback_method.seen:6:" "$WORK/invalid-generic_class_callback_method.log" ||
    { tail -n 40 "$WORK/invalid-generic_class_callback_method.log" >&2
        fail "generic_class_callback_method: diagnostic does not name the method"; }
echo 'PASS: generic methods are specialized per class and type arguments; generic-class methods stay errors'
