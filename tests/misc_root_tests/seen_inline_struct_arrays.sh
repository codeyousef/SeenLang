#!/usr/bin/env bash
# Arrays of data structs hold their elements inline: every operation keeps
# them intact and leaks nothing, `for x in` reads each element width, arrays
# created empty grow, and impossible sizes stop instead of corrupting memory.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-inline-struct-arrays
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED="$ROOT/scripts/run_attested_seen.sh"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/inline-struct-arrays.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
F="$ROOT/tests/fixtures/inline-struct-arrays"
fail() { echo "FAIL: $*" >&2; exit 1; }

compile() { # source output flags...
    local source="$1" output="$2"; shift 2
    bash "$ATTESTED" "$COMPILER" compile "$F/$source.seen" "$output" --no-cache "$@" \
        >"$WORK/$source.log" 2>&1 || { tail -n 20 "$WORK/$source.log" >&2; fail "compile $source.seen $*"; }
}

# Two rounds print the same lines; the second leaves no memory behind.
long="a name long enough to live on the heap"
cat >"$WORK/arrays.round" <<WANT
points 2000 79 77 3 8 1.5
self 101 $long 5
strings 1,100,200,200,4,5,6,7,8,9, 0 $long 39 $long 200
cleared 1 $long 6
nested 6 5 segment number 6 10
small 100 33586
literal 6 8 5 9 6 0 8
WANT
cat >"$WORK/loops.round" <<WANT
widths 250,251,252,253,true,false,true,false,0,0.5,1,1.5,GGGG0123
names 9 2,4,5a label,6a label,97,98,1,2,9
iterators 134 11 22 33 0.5 1 1.5 8 a label that does not fit inline 4
a label that does not fit inline 1 none
WANT
for mode in --fast --release; do
    for name in arrays loops; do
        compile "$name" "$WORK/$name$mode" "$mode"
        "$WORK/$name$mode" >"$WORK/$name.got" 2>"$WORK/$name.err" ||
            { tail -n 5 "$WORK/$name.err" >&2; fail "$name.seen $mode exited with an error"; }
        { cat "$WORK/$name.round" "$WORK/$name.round"; echo "kept 0"; } >"$WORK/$name.want"
        diff -u "$WORK/$name.want" "$WORK/$name.got" || fail "$name.seen $mode: wrong output"
    done
done

# A loop over an array that only the loop holds frees it when it ends.
for mode in --fast --release; do
    compile temporaries "$WORK/temporaries" "$mode"
    "$WORK/temporaries" >"$WORK/temporaries.got" || fail "temporaries.seen $mode exited with an error"
    printf '%s 0\n' literal call strings split break return objects structs nested |
        diff -u - "$WORK/temporaries.got" || fail "temporaries.seen $mode: a loop keeps its array"
done

# Pushes, reads and stores address the element directly.
mkdir -p "$WORK/ir"
compile arrays "$WORK/unused" --fast --emit-module-ir-dir "$WORK/ir" --stop-after-ir
if awk '/^define/ { inside = /@points\(/ }
        inside && /call .*@(Array_set|seen_arr_push_typed|seen_arr_get_element_ptr)\(/ { print; found = 1 }
        END { exit !found }' "$WORK"/ir/*.ll; then
    fail "points() still calls the runtime for its elements"
fi

compile capacity "$WORK/capacity" --fast
[ "$("$WORK/capacity" ok)" = "199 199 199 199 5199 199 199 200" ] ||
    fail "capacity.seen printed $("$WORK/capacity" ok)"
for which in huge huge-fill huge-capacity negative negative-fill negative-capacity; do
    if (ulimit -c 0; "$WORK/capacity" "$which") >"$WORK/cap.out" 2>"$WORK/cap.err"; then
        fail "an Array of size '$which' was created: $(cat "$WORK/cap.out")"
    fi
    grep -q 'PANIC' "$WORK/cap.err" || fail "size '$which' stopped without a message: $(cat "$WORK/cap.err")"
done
echo "PASS: inline struct arrays"
