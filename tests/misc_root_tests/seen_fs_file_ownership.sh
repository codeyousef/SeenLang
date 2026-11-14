#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-fs-file-ownership
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() {
    env -u SEEN_INTERNAL_UNMIGRATED_TESTS \
        SEEN_INTERNAL_MIGRATION_CHECK="seen_std.src.fs${SEEN_INTERNAL_MIGRATION_CHECK:+,$SEEN_INTERNAL_MIGRATION_CHECK}" \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/fs-file-ownership.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=fs-file-ownership
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
negative_log="$TMP_DIR/path-move-invalid.log"
if run_compiler check "$ROOT_DIR/seen_std/tests/fs/fs_path_move_invalid.seen" >"$negative_log" 2>&1; then
    echo 'FAIL: Path unexpectedly became Copy' >&2
    exit 1
fi
grep -Fq 'E_OWNERSHIP_USE_AFTER_MOVE' "$negative_log" || {
    cat "$negative_log" >&2
    echo 'FAIL: Path move control did not reach ownership checking' >&2
    exit 1
}
for profile in fast release undefined address; do
    compile_fixture "$profile" path-open "$ROOT_DIR/seen_std/tests/fs/fs_path_open_ownership.seen"
    run_fixture "$profile" path-open "$TMP_DIR/path-$profile.data" "$TMP_DIR"
    compile_fixture "$profile" file-owner "$ROOT_DIR/seen_std/tests/fs/fs_file_ownership_contract.seen"
    run_fixture "$profile" file-owner "$TMP_DIR/owned-$profile.data"
done
echo 'PASS: native file data metadata sparse durability lock cancellation and rejection ownership under four profiles'
