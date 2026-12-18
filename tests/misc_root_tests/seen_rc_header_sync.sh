#!/usr/bin/env bash
# The reference-count header words (static, region, view) are defined once
# for the C runtime in seen_runtime/seen_runtime.h (SEEN_RC_HEADER_*).
# Generated code repeats the same numbers as LLVM literals; this static check
# fails when either side drifts, or when the runtime grows a second copy.
# It needs no compiler, so it runs in the prebuild gates.
set -euo pipefail

ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
HEADER="$ROOT/seen_runtime/seen_runtime.h"
DROP_GLUE="$ROOT/compiler_seen/src/codegen/ir_drop_glue.seen"
STRING_EMIT="$ROOT/compiler_seen/src/codegen/ir_string_emit.seen"
STRING_LAYOUT="$ROOT/compiler_seen/src/codegen/ir_string_layout.seen"
fail() { echo "FAIL: rc header sync: $*" >&2; exit 1; }

# INT64_MIN + k as a decimal LLVM literal. Bash arithmetic overflows at 2^63,
# so compute from INT64_MAX.
literal_for() {
    local name="$1" line offset
    line="$(grep -E "^#define $name " "$HEADER")" ||
        fail "$name is not defined in seen_runtime.h"
    case "$line" in
        *"(INT64_MIN + "*")") offset="${line##*INT64_MIN + }"; offset="${offset%)*}" ;;
        *" INT64_MIN") offset=0 ;;
        *) fail "$name is not INT64_MIN or (INT64_MIN + k): $line" ;;
    esac
    # INT64_MIN + k == -(INT64_MAX - k + 1); k == 0 would overflow.
    if [ "$offset" -eq 0 ]; then echo "-9223372036854775808"; return; fi
    echo "-$((9223372036854775807 - offset + 1))"
}

static_literal="$(literal_for SEEN_RC_HEADER_STATIC)"
region_literal="$(literal_for SEEN_RC_HEADER_REGION)"
view_literal="$(literal_for SEEN_RC_HEADER_VIEW)"

grep -Fq "icmp eq i64 %h, $view_literal" "$DROP_GLUE" ||
    fail "ir_drop_glue.seen does not test the view header $view_literal"
grep -Fq "icmp eq i64 %h, $region_literal" "$DROP_GLUE" ||
    fail "ir_drop_glue.seen does not test the region header $region_literal"
grep -Fq "<{ i64 $static_literal, " "$STRING_EMIT" ||
    fail "ir_string_emit.seen does not emit the static header $static_literal"
grep -Fq "store i64 $view_literal, ptr %slot" "$STRING_LAYOUT" ||
    fail "ir_string_layout.seen does not mark a spilled string as a view"
inline_max="$(sed -n 's/^#define SEEN_STRING_INLINE_MAX //p' "$HEADER")"
grep -Fxq "let STRING_INLINE_MAX = $inline_max" "$STRING_LAYOUT" ||
    fail "ir_string_layout.seen and seen_runtime.h disagree on the inline limit"

# The runtime has one definition: no second #define, no raw header literals.
defs="$(grep -rhoE '^#define SEEN_RC_HEADER_[A-Z]+' "$ROOT/seen_runtime" | sort | uniq -d)"
[ -z "$defs" ] || fail "SEEN_RC_HEADER_* defined more than once: $defs"
# Comment lines (//, /*, and " * " continuations) may name the values.
if grep -HnE 'INT64_MIN \+ [12]([^0-9]|$)' "$ROOT/seen_runtime"/*.c "$ROOT/seen_runtime"/*.h |
    grep -vE ':[0-9]+:[[:space:]]*(/[*/]|\*)|:[0-9]+:#define SEEN_RC_HEADER_'; then
    fail "raw INT64_MIN + k header literal in the runtime; use SEEN_RC_HEADER_*"
fi

echo "PASS: rc header sync (static $static_literal, region $region_literal, view $view_literal)"
