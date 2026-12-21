#!/usr/bin/env bash
# Texts of up to 14 bytes are held in the String value itself. They behave as
# longer ones do, allocate nothing, and C code still reads length and address.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-short-strings
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED="$ROOT/scripts/run_attested_seen.sh"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/short-strings.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
F="$ROOT/tests/fixtures/short-strings"
fail() { echo "FAIL: $*" >&2; exit 1; }

for inline in 1 0; do
    clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize=undefined \
        -fno-sanitize-recover=all -DINLINE="$inline" -I "$ROOT/seen_runtime" -c \
        "$ROOT/tests/compiler_regressions/seen_string_inline_contract.c" -o "$WORK/contract.o"
    clang -O1 -g -pthread -fsanitize=undefined -fno-sanitize-recover=all "$WORK/contract.o" \
        "$ROOT/seen_runtime/seen_runtime.c" "$ROOT/seen_runtime/seen_region.c" \
        -o "$WORK/contract" -lm -ldl >"$WORK/log" 2>&1 ||
        { tail -n 20 "$WORK/log" >&2; fail "the runtime contract does not build"; }
    "$WORK/contract" || fail "runtime contract, inline=$inline"
done

# No direct use of the two words is left in the runtime.
clang -fsyntax-only -w -DSEEN_STRING_FIELDS_PRIVATE -I "$ROOT/seen_runtime" \
    "$ROOT/seen_runtime/seen_runtime.c" || fail "the runtime reads a String's words directly"

mkdir -p "$WORK/app/native"
cp "$F/texts.seen" "$F/Seen.toml" "$WORK/app/"
clang -O2 -Wall -Wextra -Werror -fPIC -shared "$F/texts.c" -o "$WORK/app/native/libshort_texts.so"
cat >"$WORK/want" <<'WANT'
c 3071507 749
-9223372036854775807 1234567 true 0.5
noted 895000
c 3071507 749
-9223372036854775807 1234567 true 0.5
kept 0
WANT
for mode in --fast --release; do
    (cd "$WORK/app"; bash "$ATTESTED" "$COMPILER" compile texts.seen "$WORK/texts" --no-cache "$mode") \
        >"$WORK/log" 2>&1 || { tail -n 20 "$WORK/log" >&2; fail "compile texts.seen $mode"; }
    "$WORK/texts" >"$WORK/got" 2>"$WORK/err" ||
        { tail -n 5 "$WORK/err" >&2; fail "texts.seen $mode exited with an error"; }
    diff -u "$WORK/want" "$WORK/got" || fail "texts.seen $mode: wrong output"
done
echo "PASS: short strings live in the String value and behave like longer ones"
