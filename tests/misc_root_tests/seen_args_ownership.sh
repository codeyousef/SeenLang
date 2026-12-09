#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-args-ownership
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
unset SEEN_INTERNAL_UNMIGRATED_TESTS
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/args-ownership.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=args-ownership
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
for profile in fast release undefined address; do
    compile_case "$profile" args "$ROOT_DIR/tests/fixtures/args-ownership/main.seen" \
        "argument snapshot payload longer than small string storage"
    grep -Fxq 'PASS: args cleanup preserves String copies and restores live bytes' "$TMP_DIR/args-$profile.log"
done
echo 'PASS: argument ownership in fast/release/UBSan/ASan'
