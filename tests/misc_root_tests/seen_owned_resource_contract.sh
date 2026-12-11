#!/usr/bin/env bash
set -euo pipefail

# P0-OWN-001: the compiler rejects use of a moved owned resource. It runs in
# Stage-1 acceptance and the Qwen G0 baseline, and on its own against the
# checkout compiler, like the other contracts: SEEN_OWNERSHIP_COMPILER or
# COMPILER selects another compiler. A missing compiler is a failure, never a
# skip.
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
FIXTURES="$ROOT_DIR/tests/fixtures/p0-own-001"
COMPILER="${SEEN_OWNERSHIP_COMPILER:-${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}}"
fail(){ echo "FAIL: P0-OWN-001 contract: $*" >&2; exit 1; }

[ -x "$COMPILER" ] || fail "compiler is not executable: $COMPILER"
mkdir -p "$ROOT_DIR/.seen"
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
