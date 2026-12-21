#!/usr/bin/env bash
# A nullable value reads as its payload wherever a null test proves it, if and
# when arms may mix nullable and plain values, and a value that may be null is
# rejected wherever a plain one is needed.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-nullable-values
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED="$ROOT/scripts/run_attested_seen.sh"
FIXTURE="$ROOT/tests/fixtures/nullable-values"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/nullable-values.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

for mode in --fast --release; do
    for name in values copies; do
        bash "$ATTESTED" "$COMPILER" compile "$FIXTURE/$name.seen" "$WORK/$name" --no-cache "$mode" \
            >"$WORK/log" 2>&1 || { tail -n 20 "$WORK/log" >&2; fail "compile $name.seen $mode"; }
        "$WORK/$name" >"$WORK/got" 2>"$WORK/err" ||
            { tail -n 5 "$WORK/err" >&2; fail "$name.seen $mode exited with an error"; }
        diff -u "$FIXTURE/$name.txt" "$WORK/got" || fail "$name.seen $mode: wrong output"
    done
done

cat >"$WORK/prefix" <<'SEEN'
data struct Row { let a: Int; let s: String }
class Node { var v: Int; var maybe: Int?; var next: Node? }
fun yes() r: Bool { return true }
fun takes(v: Int) { println(v.toString()) }
fun value(n: Node) r: Int { return n.v }
fun change(n: Node) { n.maybe = null }
SEEN
count=0
while IFS='|' read -r want body; do
    case "$want" in ''|'#'*) continue ;; esac
    count=$((count + 1))
    { cat "$WORK/prefix"
      echo "fun uses(q: Int?, f: Float?, s: String?, r: Row?, n: Node, b: Bool?) {"
      printf '%s\n' "${body//; /$'\n'}"
      echo "}"
      echo "fun main() { }"; } >"$WORK/case.seen"
    status=0
    bash "$ATTESTED" "$COMPILER" check "$WORK/case.seen" >"$WORK/log" 2>&1 || status=$?
    if [ "$want" = ok ]; then
        [ "$status" = 0 ] || { grep -m2 'error' "$WORK/log" >&2; fail "rejected: $body"; }
    else
        [ "$status" != 0 ] && grep -q "error\[$want\]" "$WORK/log" ||
            { grep -m2 'error' "$WORK/log" >&2 || true; fail "expected $want: $body"; }
    fi
done <"$FIXTURE/rejected.txt"
[ "$count" -ge 37 ] || fail "only $count cases ran"
echo "PASS: nullable values are plain only where a null test proves them"
