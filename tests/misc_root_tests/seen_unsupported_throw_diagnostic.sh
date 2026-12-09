#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-unsupported-throw
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
RUNNER="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/unsupported-throw.XXXXXX")"
for language in en es; do
    source="$ROOT/tests/fixtures/unsupported-throw/main.seen"
    if [ "$language" = es ]; then source="$ROOT/tests/fixtures/unsupported-throw/spanish.seen"; fi
    for action in check compile; do
        output="$WORK/$language-$action"
        args=("$action" "$source")
        if [ "$action" = compile ]; then args+=("$output" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1); fi
        status=0
        env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$RUNNER" "$COMPILER" \
            "${args[@]}" --language "$language" >"$output.log" 2>&1 || status=$?
        case "$status" in 124|125|126|127|137|143) cat "$output.log" >&2; exit "$status" ;; esac
        if [ "$status" != 1 ] || ! grep -Fq E_THROW_UNSUPPORTED "$output.log" || [ -e "$output" ]; then
            cat "$output.log" >&2
            echo "FAIL: $language $action did not reject unsupported throw before emission" >&2
            exit 1
        fi
    done
done
ROOT_DIR="$ROOT"
TMP_DIR="$WORK"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=unsupported-throw
ATTESTED_SEEN="$RUNNER"
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$RUNNER" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_PACKAGE_CLIENT="$ROOT/.seen/agent-tools/seen-pkg" GOPROXY=off GOSUMDB=off
source "$ROOT/scripts/compiled_fixture_support.sh"
compile_case fast parser-try "$ROOT/compiler_seen/tests/parser_try_catch_fields.seen"
grep -Fxq 'PASS: try/catch field parsing preserves throw children and catch bindings' "$TMP_DIR/parser-try-fast.log"
echo 'PASS: unsupported throw fails check and compile in English and Spanish'
