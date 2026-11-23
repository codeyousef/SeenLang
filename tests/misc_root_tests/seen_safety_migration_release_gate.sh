#!/usr/bin/env bash
# 0.23.0 release gate for the memory-safety migration (FEL-3125, design
# section 8.4). Seen ships one rule set for all code. This gate FAILS while
# any part of the temporary internal migration mechanism remains:
#   1. the unmigrated-module list in typechecker/safety_mode.seen is non-empty;
#   2. any tracked file still references an internal SEEN_INTERNAL_* switch
#      (the test switch, or any switch that turns a safety check off);
#   3. any removed user-facing knob exists in the compiler.
# While the list is non-empty there is one known interim soundness gap: a
# checked caller trusts an unmigrated, unchecked callee to treat its
# unannotated parameters as borrows (typechecker/ownership_rules.seen). An
# empty list, which this gate requires, closes it.
# It is expected to fail during development and is deliberately not part of
# scripts/seen_stage1_acceptance.sh or scripts/ci_required.sh. It needs no
# compiler and only reads tracked source files.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
SAFETY_MODE="$ROOT_DIR/compiler_seen/src/typechecker/safety_mode.seen"
SELF="tests/misc_root_tests/seen_safety_migration_release_gate.sh"
SWITCH_PATTERN=SEEN_INTERNAL_[A-Z0-9_]+
failures=0

report() {
    failures=$((failures + 1))
    echo "RELEASE GATE: $*" >&2
}

# git grep returns 1 for an empty result and a higher status for a failed scan.
matching_files() {
    local status=0
    git -c grep.threads=1 grep -l "$@" || status=$?
    if (( status > 1 )); then
        echo "FAIL: could not scan tracked sources (git grep exited $status)" >&2
        return "$status"
    fi
}

cd "$ROOT_DIR"
if ! git ls-files --error-unmatch -- "$SELF" >/dev/null; then
    echo "FAIL: the source index must contain the migration release gate" >&2
    exit 2
fi

# 1. Unmigrated-module list.
if [ -f "$SAFETY_MODE" ]; then
    unmigrated=$(awk '
        /^\/\/ BEGIN UNMIGRATED MODULE LIST/ { inside = 1; next }
        /^\/\/ END UNMIGRATED MODULE LIST/ { inside = 0 }
        inside && /\.push\("/ { count++ }
        END { print count + 0 }' "$SAFETY_MODE")
    if [ "$unmigrated" -gt 0 ]; then
        report "$unmigrated module(s) are still on the unmigrated list in compiler_seen/src/typechecker/safety_mode.seen"
    fi
    grep -q '^// BEGIN UNMIGRATED MODULE LIST' "$SAFETY_MODE" &&
        report "the unmigrated-module list section still exists in safety_mode.seen"
fi

# 1b. Development-only migration check override (FEL-3128).
if [ -f "$SAFETY_MODE" ] &&
    grep -q -e 'INTERNAL MIGRATION CHECK OVERRIDE' \
        -e 'SEEN_INTERNAL_MIGRATION_CHECK' "$SAFETY_MODE"; then
    report "the development-only SEEN_INTERNAL_MIGRATION_CHECK override still exists in safety_mode.seen"
fi
override_files=$(matching_files -F SEEN_INTERNAL_MIGRATION_CHECK -- . ":!$SELF" \
    ':!docs' ':!compiler_seen/src/typechecker/safety_mode.seen')
if [ -n "$override_files" ]; then
    report "the development-only SEEN_INTERNAL_MIGRATION_CHECK override is still referenced by:"
    printf '%s\n' "$override_files" | sed 's/^/    /' >&2
fi

# 2. Internal switches: the test switch and any switch that turns a check off.
switch_files=$(matching_files -E "$SWITCH_PATTERN" -- . ":!$SELF" ':!docs')
if [ -n "$switch_files" ]; then
    report "internal switches ($SWITCH_PATTERN) are still referenced by:"
    git -c grep.threads=1 grep -n -o -E "$SWITCH_PATTERN" -- . ":!$SELF" ':!docs' |
        sed 's/^/    /' >&2
fi

# 2b. Internal unsafe migration audit (FEL-3116), deleted with the list.
audit_files=$(matching_files -F SEEN_INTERNAL_UNSAFE_AUDIT -- . ":!$SELF" ':!docs')
if [ -n "$audit_files" ]; then
    report "the internal unsafe audit device is still referenced by:"
    printf '%s\n' "$audit_files" | sed 's/^/    /' >&2
fi

# 2c. Safety levels and modes. There is one rule set; the only migration
# device is the unmigrated list above. The removed level API must not come
# back in code or tests.
level_files=$(matching_files -E \
    -e '\bsafetyLevel(Legacy|Strict|Trusted|Name)\b' \
    -e '\b(moduleSafetyLevel|moduleSafetyIsStrict|setModuleSafetyLevel)\b' \
    -e '\b(classifyModuleSafety|registerModuleSafety|recordedModuleSafety)\b' \
    -e '\b(callerLevel|calleeLevel)\b' \
    -- compiler_seen seen_std tests scripts ":!$SELF")
if [ -n "$level_files" ]; then
    report "a removed safety-level API is referenced by:"
    printf '%s\n' "$level_files" | sed 's/^/    /' >&2
fi

# 2d. Interim convention decorators (safety-ergonomics 10.4, F11a) must not
# reach the seed refresh (moved here from seen_safety_syntax_contract.sh).
interim_files=$(matching_files -E '@(receiver|return)_convention' \
    -- compiler_seen/src seen_std/src)
if [ -n "$interim_files" ]; then
    report "interim convention decorators remain in:"
    printf '%s\n' "$interim_files" | sed 's/^/    /' >&2
fi

# 3. Removed user-facing knobs.
knob_files=$(matching_files -E -e '--safety[= ]' -e '//! *safety:' \
    -e 'E_SAFETY_PRAGMA' -e 'E_SAFETY_MIXED_DROP_MODE' \
    -e 'W_SAFETY_LEGACY_IMPORT' -- compiler_seen/src seen_std/src)
if [ -n "$knob_files" ]; then
    report "a removed user-facing safety knob exists in:"
    printf '%s\n' "$knob_files" | sed 's/^/    /' >&2
fi
manifest_key_files=$(matching_files -E '^[[:space:]]*safety[[:space:]]*=' \
    -- '*Seen.toml')
if [ -n "$manifest_key_files" ]; then
    report "a manifest declares a safety key:"
    printf '%s\n' "$manifest_key_files" | sed 's/^/    /' >&2
fi

if [ "$failures" -gt 0 ]; then
    echo "FAIL: memory-safety migration is not complete ($failures finding(s)); 0.23.0 must not ship" >&2
    exit 1
fi
echo "PASS: memory-safety migration complete; no temporary mechanism remains"
