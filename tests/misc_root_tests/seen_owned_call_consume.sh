#!/usr/bin/env bash
# A consuming method call on a local bound from intoOk()/intoErr()/intoSome()
# or another owned call result moves that local; automatic drop must not free
# it again. Plain and AddressSanitizer runs.
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-owned-call-consume
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
# Full rules: automatic drop is what would free the moved local again.
unset SEEN_INTERNAL_UNMIGRATED_TESTS
TMP_DIR=$(mktemp -d "$SEEN_ARTIFACT_ROOT/owned-call-consume.XXXXXX")
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=owned-call-consume
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
source="$ROOT_DIR/tests/memory/test_owned_call_local_consume.seen"
for profile in fast address; do
    compile_case "$profile" consume "$source"
    grep -Fxq 'PASS: consuming calls move locals bound from owned call results' \
        "$TMP_DIR/consume-$profile.log"
done
echo 'PASS: consuming calls move owned-call locals exactly once (plain and ASan)'
