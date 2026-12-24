#!/usr/bin/env bash
# Members of array elements, loop variables and values bound from them are
# checked like any other: unknown ones, unguarded nullable ones and fields of
# an @unsafe class are errors. Classes may be named List or Array, not Int.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-member-checks
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED="$ROOT/scripts/run_attested_seen.sh"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/member-checks.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
F="$ROOT/tests/fixtures/member-checks"
fail() { echo "FAIL: $*" >&2; exit 1; }

bash "$ATTESTED" "$COMPILER" compile "$F/accepted.seen" "$WORK/accepted" --fast --no-cache \
    >"$WORK/accepted.log" 2>&1 || { tail -n 20 "$WORK/accepted.log" >&2; fail "compile accepted.seen"; }
[ "$("$WORK/accepted")" = "4 true 25" ] || fail "accepted.seen printed $("$WORK/accepted")"

bash "$ATTESTED" "$COMPILER" check "$F/types_accepted.seen" >"$WORK/types.log" 2>&1 ||
    { tail -n 20 "$WORK/types.log" >&2; fail "check types_accepted.seen"; }
for name in rejected reserved types_rejected; do
    if bash "$ATTESTED" "$COMPILER" check "$F/$name.seen" >"$WORK/$name.log" 2>&1; then
        fail "$name.seen passed the check"
    fi
    sed 's/\x1b\[[0-9;]*m//g' "$WORK/$name.log" |
        awk '/^error\[/ { split($0, p, /[][]/); code = p[2] }
             code != "" && /-->/ { n = split($0, q, ":"); print q[n - 1], code; code = "" }' |
        sort -u >"$WORK/$name.got"
    awk '{ at = index($0, "//! "); if (at) print NR, substr($0, at + 4) }' "$F/$name.seen" |
        sort -u >"$WORK/$name.want"
    diff -u "$WORK/$name.want" "$WORK/$name.got" || fail "$name.seen: unexpected diagnostics"
done
# An unqualified call in a class means the class's own method.
P="$ROOT/tests/fixtures/own-method-call"
cp -R "$P" "$WORK/own"
(cd "$WORK/own" && bash "$ATTESTED" "$COMPILER" compile src/main.seen "$WORK/own-bin" --fast --no-cache) \
    >"$WORK/own.log" 2>&1 || { tail -n 20 "$WORK/own.log" >&2; fail "compile own-method-call"; }
[ "$("$WORK/own-bin" | tr '\n' '|')" = "12 12 12 34 5 1 8|1001 1100|" ] ||
    fail "own-method-call printed $("$WORK/own-bin")"
echo "PASS: member checks"
