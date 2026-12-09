#!/usr/bin/env bash
# Mock-only: no compiler, linker, or native fixture is executed.
set -euo pipefail
ROOT=$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)
source "$ROOT/scripts/artifact_root.sh"
seen_artifact_root_init "$ROOT"
SCOPE=$(seen_artifact_scope_init rebuild-fixed-point-test)
TEST_ROOT=$(seen_artifact_mktemp_dir "$SCOPE" run)
trap 'rm -rf -- "$TEST_ROOT"' EXIT
# Exercise the actual production functions without executing script setup.
awk '/^require_bootstrap_fixed_point\(\)/ { inside=1 }
     /^recover_with_preserved_production_compiler\(\)/ { inside=0 }
     inside { print }' "$ROOT/scripts/safe_rebuild.sh" > "$TEST_ROOT/functions.sh"
source "$TEST_ROOT/functions.sh"
fail() { echo "fixed-point regression: $*" >&2; exit 1; }
REPO_ROOT="$TEST_ROOT"; COMPILER_SOURCE=compiler.seen
STAGE2="$TEST_ROOT/stage2"; STAGE3="$TEST_ROOT/stage3"
SOURCE_PACKAGE_CLIENT=matched-client; OPT_WRAPPER_DIR="$TEST_ROOT"
FORK_SERIALIZER_SO=attested-serializer; RECOVERY_TIMEOUT_SECS=1800
MAIN_COMPILER_VMEM_KB=100; SEEN_JOBS=1; SEEN_OPT_JOBS=1
RELEASE_TARGET_CPU_FLAG=--target-cpu=x86-64
compiler_reports_checkout_version() { [ "${BAD_ADMISSION:-}" != "$1" ]; }
compiler_serializer_applicable() { [ "${BAD_SERIALIZER:-}" != "$1" ]; }
tier_builder_supports_jobs() { return 0; }
tier_builder_supports_no_fork() { return 1; }
clean_rebuild_caches() { CLEANS=$((CLEANS+1)); }
cleanup_smoke_build_state() { IR_CLEANS=$((IR_CLEANS+1)); }
smoke_test_compiler() { SMOKES=$((SMOKES+1)); [ "${BAD_SMOKE:-}" != "$1" ]; }
run_guarded_command_to_log_with_failure_watch() {
    CALLS=$((CALLS+1))
    [ "$1" = "recovered bootstrap stage$((CALLS+1))" ] || fail 'stage order'
    [ "$2" = 1800 ] && [ "$3" = 100 ] || fail 'resource guard changed'
    shift 4
    local arg output='' previous='' all=" $* "
    [[ "$all" == *' env -u SEEN_FROZEN_IR_COMPAT -u SEEN_FORK_SERIALIZER_ROOT_PID '* ]] || fail 'frozen capability inherited'
    local expected_builder="$TEST_ROOT/recovery"
    if [ "$CALLS" = 2 ]; then expected_builder="$STAGE2"; fi
    [[ "$all" == *" SEEN_FORK_SERIALIZER_TARGET=$expected_builder "* ]] || fail 'wrong stage builder'
    [[ "$all" == *' SEEN_PACKAGE_CLIENT=matched-client '* ]] || fail 'unpaired package client'
    [[ "$all" == *' --fast --no-cache --jobs 1 --opt-jobs 1 --target-cpu=x86-64 '* ]] || fail 'unequal or uncapped stage flags'
    for arg in "$@"; do
        if [ "$previous" = "$COMPILER_SOURCE" ]; then output="$arg"; break; fi
        previous="$arg"
    done
    [ "$output" = "$STAGE2" ] || [ "$output" = "$STAGE3" ] || fail 'unexpected stage output'
    [ ! -e "$output" ] || fail 'stale stage output reused'
    if [ "$CALLS" = "${FAIL_AT:-0}" ]; then return "$FAIL_STATUS"; fi
    printf '%s\n' "${CONTENTS:-same compiler}" > "$output"
    if [ "$CALLS" = 2 ] && [ "${MISMATCH:-0}" = 1 ]; then echo different >> "$output"; fi
    chmod +x "$output"
}
reset_case() {
    CALLS=0; CLEANS=0; IR_CLEANS=0; SMOKES=0; VERIFIED=old-untrusted
    BAD_ADMISSION=''; BAD_SERIALIZER=''; BAD_SMOKE=''; FAIL_AT=0; MISMATCH=0
    printf 'stale\n' > "$STAGE2"; printf 'stale\n' > "$STAGE3"
    chmod -x "$STAGE2" "$STAGE3"
}
reset_case
certify_recovered_bootstrap "$TEST_ROOT/recovery" || fail 'valid two-stage proof rejected'
[ "$CALLS:$CLEANS:$IR_CLEANS:$SMOKES:$VERIFIED" = "2:2:2:2:$STAGE3" ] || fail 'single-build recovery certified'
reset_case; MISMATCH=1
if certify_recovered_bootstrap "$TEST_ROOT/recovery"; then fail 'mismatch certified'; fi
[ -z "$VERIFIED" ] || fail 'mismatch published compiler'
for FAIL_STATUS in 1 124 125 126 127 137 143; do
    for stage in 1 2; do
        reset_case; FAIL_AT=$stage; status=0
        certify_recovered_bootstrap "$TEST_ROOT/recovery" || status=$?
        [ "$status" = "$FAIL_STATUS" ] || fail "failure status $FAIL_STATUS lost at stage $stage"
        [ -z "$VERIFIED" ] || fail 'failed compile published compiler'
        [ "$CALLS" = "$stage" ] || fail 'build continued after failure'
    done
done
for boundary in BAD_ADMISSION BAD_SERIALIZER BAD_SMOKE; do
    for path in "$TEST_ROOT/recovery" "$STAGE2" "$STAGE3"; do
        # Recovery candidate already passed its smoke in the caller.
        [ "$boundary:$path" != "BAD_SMOKE:$TEST_ROOT/recovery" ] || continue
        reset_case; printf -v "$boundary" '%s' "$path"
        if certify_recovered_bootstrap "$TEST_ROOT/recovery"; then fail "$boundary accepted $path"; fi
        [ -z "$VERIFIED" ] || fail 'failed admission published compiler'
    done
done
reset_case
if require_bootstrap_fixed_point "$STAGE2" "$STAGE3"; then fail 'non-executable files certified'; fi
chmod +x "$STAGE2" "$STAGE3"
rm "$STAGE3"; ln -s "$STAGE2" "$STAGE3"
if require_bootstrap_fixed_point "$STAGE2" "$STAGE3"; then fail 'alias stages certified'; fi
python3 - "$ROOT/scripts/safe_rebuild.sh" <<'PY'
import pathlib, sys
s = pathlib.Path(sys.argv[1]).read_text()
assert 'VERIFIED="$STAGE3_RECOVERY"' not in s
assert 'Note: Stage2 != Stage3' not in s
# The last, unconditional (top-level) fixed-point check precedes candidate
# publication, verify acceptance and every production install.
final = s.rindex('\nrequire_bootstrap_fixed_point "$STAGE2" "$STAGE3" || exit $?')
assert final < s.index('if [ "$BOOTSTRAP_CANDIDATE_ONLY" = 1 ]; then', final)
assert final < s.index('run_stage1_acceptance_checks "$VERIFIED" verify')
assert final < s.index('safe_rebuild_install_checkout_file "$VERIFIED"')
PY
echo 'fixed-point regression: PASS (mock-only)'
