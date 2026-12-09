#!/usr/bin/env bash
set -euo pipefail

# P0-OWN-001: the compiler rejects use of a moved owned resource. This needs a
# built compiler, so it runs in Stage-1 acceptance (SEEN_OWNERSHIP_COMPILER)
# and in the manual Qwen G0 baseline (COMPILER), not in the static CI lane.
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
FIXTURES="$ROOT_DIR/tests/fixtures/p0-own-001"
COMPILER="${SEEN_OWNERSHIP_COMPILER:-${COMPILER:-}}"
fail(){ echo "FAIL: P0-OWN-001 contract: $*" >&2; exit 1; }

[ -n "$COMPILER" ] ||
    fail "set SEEN_OWNERSHIP_COMPILER (or COMPILER) to the compiler under test"
[ -x "$COMPILER" ] || fail "compiler is not executable: $COMPILER"
for fixture in use_after_move conditional_move c_resource_use_after_move; do
    log="$ROOT_DIR/.seen/p0-own-001-$fixture.log"
    # Every rule on: each fixture's callee really consumes its argument.
    if env -u SEEN_INTERNAL_UNMIGRATED_TESTS "$COMPILER" check \
        "$FIXTURES/invalid/$fixture.seen" >"$log" 2>&1; then
        fail "$fixture was accepted"
    fi
done
grep -Fq E_OWNERSHIP_USE_AFTER_MOVE \
    "$ROOT_DIR/.seen/p0-own-001-use_after_move.log" ||
    fail "deterministic use-after-move diagnostic"
grep -Fq E_OWNERSHIP_POSSIBLY_MOVED \
    "$ROOT_DIR/.seen/p0-own-001-conditional_move.log" ||
    fail "control-flow ownership diagnostic"
grep -Fq E_OWNERSHIP_USE_AFTER_MOVE \
    "$ROOT_DIR/.seen/p0-own-001-c_resource_use_after_move.log" ||
    fail "foreign-resource ownership diagnostic"
echo "PASS: move-only owned-resource semantics"
