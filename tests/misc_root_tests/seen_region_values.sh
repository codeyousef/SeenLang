#!/usr/bin/env bash
# Immutable objects made in a region live in it only when none of them can
# leave: the fixture hands values out in every other way and reads them later.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-region-values
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED="$ROOT/scripts/run_attested_seen.sh"
SOURCE="$ROOT/tests/fixtures/region-values/values.seen"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/region-values.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
compile() { # output flags...
    local output="$1"; shift
    bash "$ATTESTED" "$COMPILER" compile "$SOURCE" "$output" --no-cache "$@" \
        >"$WORK/log" 2>&1 || { tail -n 20 "$WORK/log" >&2; fail "compile values.seen $*"; }
}

round="11 12 14 14 15 16 17: 21/1.5 22/1.5 23/1.5 24/1.5 25/1.5: 1499774 32 29 7"
printf '%s\n%s\nkept 0\n' "$round" "$round" >"$WORK/want"
for mode in --fast --release; do
    compile "$WORK/values" "$mode"
    "$WORK/values" >"$WORK/got" 2>"$WORK/err" ||
        { tail -n 5 "$WORK/err" >&2; fail "values.seen $mode exited with an error"; }
    diff -u "$WORK/want" "$WORK/got" || fail "values.seen $mode: wrong output"
done

# Which functions allocate in the region, and which must not.
mkdir -p "$WORK/ir"
compile "$WORK/unused" --fast --emit-module-ir-dir "$WORK/ir" --stop-after-ir
calls() { # function callee
    awk -v name="@$1(" -v callee="@$2(" '
        /^define/ { inside = index($0, name) > 0; if (inside) seen = 1 }
        inside && /call / && index($0, callee) { count++ }
        END { if (!seen) { print "missing"; exit } print count + 0 }' "$WORK"/ir/*.ll
}
for name in walk grid early; do
    [ "$(calls "$name" seen_value_alloc_owned)" = 0 ] &&
        [ "$(calls "$name" seen_region_value_alloc)" -gt 0 ] ||
        fail "$name() keeps counted objects for values that stay in its region"
done
for name in returned assigned assignedElement throughCall throughArray throughMethod \
    throughResult throughGlobal throughPair throughClosure throughWhen; do
    [ "$(calls "$name" seen_region_value_alloc)" = 0 ] ||
        fail "$name() lets a value leave the region that holds it"
done
echo "PASS: values stay in a region only when nothing keeps them"
