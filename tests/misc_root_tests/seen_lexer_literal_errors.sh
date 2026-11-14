#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-lexer-literal-errors
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/lexer-literal-errors.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=lexer-literal-errors
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
source "$ROOT/scripts/compiled_fixture_support.sh"
for profile in fast release undefined address; do
    compile_case "$profile" malformed "$ROOT/compiler_seen/tests/lexer_literal_errors.seen"
    grep -Fxq 'PASS: malformed lexer literals report Error tokens and terminate' "$TMP_DIR/malformed-$profile.log"
    compile_case "$profile" native-builder-fields "$ROOT/tests/fixtures/string-builder-ownership/native-fields.seen" \
        "$ROOT/releases/compatibility-manifest.json"
    grep -Fxq 'PASS: native StringBuilder fields and canonical JSON preserve layout and ownership' \
        "$TMP_DIR/native-builder-fields-$profile.log"
    compile_case "$profile" compatibility-owners "$ROOT/compiler_seen/tests/compatibility_owner_roundtrip.seen" \
        "$ROOT/releases/compatibility-manifest.json"
    grep -Fxq 'PASS: compatibility owner roundtrip and rejection return to allocation baseline' \
        "$TMP_DIR/compatibility-owners-$profile.log"
done
echo 'PASS: lexer malformed literals in fast/release/UBSan/ASan'
