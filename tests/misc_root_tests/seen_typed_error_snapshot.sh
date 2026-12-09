#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-typed-error-snapshot
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
unset SEEN_INTERNAL_UNMIGRATED_TESTS
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/typed-error-snapshot.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=typed-error-snapshot
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
source="$ROOT_DIR/tests/fixtures/typed-error-snapshot/main.seen"
run_compiler check "$source" > "$TMP_DIR/check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" snapshots "$source"
    grep -Fq 'PASS: typed errors snapshot owned native-code wrappers' "$TMP_DIR/snapshots-$profile.log"
done
