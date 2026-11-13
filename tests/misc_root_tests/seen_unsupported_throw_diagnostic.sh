#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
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
        if [ "$action" = compile ]; then args+=("$output" --fast --no-cache --jobs 1 --opt-jobs 1); fi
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
echo 'PASS: unsupported throw fails check and compile in English and Spanish'
