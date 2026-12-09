#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
SCOPE=seen-sha256-finalize-ownership
CAPPED="$ROOT_DIR/scripts/run_capped_regression.sh"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi

COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
SOURCE="$ROOT_DIR/tests/fixtures/sha256_finalize_ownership.seen"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/sha256-ownership.XXXXXX")"

TMP_DIR="$WORK"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=sha256-ownership
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
# Preserve the original explicit release/ThinLTO x86-64 coverage.
seen_fixture_release_flags=(--release --lto=thin)
FIXTURE_TARGET_CPU=x86-64
for closure in mixed strict; do
    unset SEEN_INTERNAL_MIGRATION_CHECK
    if [ "$closure" = strict ]; then export SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src; fi
    for profile in fast release undefined address; do
        compile_case "$profile" "finalize-$closure" "$SOURCE"
        grep -Fxq 'PASS: SHA-256 allocator baseline' "$TMP_DIR/finalize-$closure-$profile.log" || {
            echo "FAIL: $closure $profile SHA-256 ownership result is missing" >&2
            exit 1
        }
    done
done

echo 'PASS: mixed and strict four-profile SHA-256 ownership'
