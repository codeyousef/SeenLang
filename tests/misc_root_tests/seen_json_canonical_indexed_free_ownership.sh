#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-json-canonical-indexed-free-ownership
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi

COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/json-class-ownership.XXXXXX")"

for profile in fast release; do
    flags=(--no-cache --frozen --target-cpu=x86-64 --jobs 1 --opt-jobs 1)
    if [ "$profile" = fast ]; then
        flags+=(--fast)
    else
        flags+=(--release --lto=thin)
    fi
    for fixture in json_canonical_ownership indexed_class_free_ownership; do
        source="$ROOT_DIR/tests/fixtures/$fixture.seen"
        output="$WORK/$fixture-$profile"
        ir_dir="$WORK/$fixture-$profile-ir"
        log="$WORK/$fixture-$profile.log"
        timeout --foreground --kill-after=10s 900s \
            bash "$ATTESTED_SEEN" "$COMPILER" check "$source" \
            >"$log" 2>&1 || {
                tail -c 32768 "$log" >&2
                echo "FAIL: $profile $fixture frontend check" >&2
                exit 1
            }
        timeout --foreground --kill-after=10s 900s \
            bash "$ATTESTED_SEEN" "$COMPILER" compile "$source" "$output" \
            "${flags[@]}" --emit-module-ir-dir "$ir_dir" \
            >>"$log" 2>&1 || {
                tail -c 32768 "$log" >&2
                echo "FAIL: $profile $fixture compilation" >&2
                exit 1
            }
        timeout --foreground --kill-after=5s 120s "$output" \
            >>"$log" 2>&1 || {
                tail -c 32768 "$log" >&2
                echo "FAIL: $profile $fixture execution" >&2
                exit 1
            }
    done
    grep -Fxq 'PASS: canonical JSON allocator baseline' \
        "$WORK/json_canonical_ownership-$profile.log"
    grep -Fxq 'PASS: indexed class free restores accounting' \
        "$WORK/indexed_class_free_ownership-$profile.log"
    ir_dir="$WORK/indexed_class_free_ownership-$profile-ir"
    if rg --no-ignore -q '@ProbeOwner_free' "$ir_dir"; then
        echo "FAIL: $profile indexed class free retained unresolved method" >&2
        exit 1
    fi
    # Class storage is allocated and released through the typed inline
    # storage pair. The indexed element free (a pointer loaded from the
    # Array's data) must release exactly the size and alignment the
    # constructors allocated for ProbeOwner's { i64 } layout.
    python3 - "$ir_dir" <<'PYIR' || {
from pathlib import Path
import re
import sys

ir = "\n".join(p.read_text() for p in sorted(Path(sys.argv[1]).glob("*.ll")))
body = re.search(r'^define[^\n]*@oneCycle\(\)[^\n]*\{\n(.*?)^}', ir, re.M | re.S)
assert body, "missing oneCycle"
body = body.group(1)
layout = r'getelementptr \{ i64 \}, ptr null, i32 1\n\s*(%\w+) = ptrtoint ptr %\w+ to i64\n' \
    r'\s*(%\w+) = icmp ult i64 %\w+, 8\n\s*(%\w+) = select i1 %\w+, i64 8, i64 %\w+\n' \
    r'\s*%\w+ = getelementptr \{ i8, \{ i64 \} \}, ptr null, i32 0, i32 1\n' \
    r'\s*(%\w+) = ptrtoint ptr %\w+ to i64\n'
allocs = re.findall(layout + r'\s*%\w+ = call ptr @seen_inline_storage_alloc\(i64 (%\w+), i64 (%\w+)\)', body)
frees = re.findall(r'(%\w+) = load ptr, ptr %\w+\n\s*(%\w+) = ptrtoint ptr \1 to i64\n'
                   r'\s*(%\w+) = inttoptr i64 \2 to ptr\n\s*%\w+ = ' + layout +
                   r'\s*call void @seen_inline_storage_free\(ptr \3, i64 (%\w+), i64 (%\w+)\)', body)
assert len(allocs) == 3, "ProbeOwner constructors must allocate its { i64 } storage"
for alloc in allocs:
    assert alloc[4] == alloc[2] and alloc[5] == alloc[3], "allocation size/alignment mismatch"
assert frees, "indexed element free must release the loaded element's { i64 } storage"
for free in frees:
    assert free[7] == free[5] and free[8] == free[6], "indexed free size/alignment mismatch"
assert "@seen_pool_free(" not in body, "class storage must not use the untyped pool release"
print("PASS: indexed class free releases the allocated inline storage")
PYIR
        echo "FAIL: $profile indexed class free omitted accounted release" >&2
        exit 1
    }
done

echo 'PASS: fast and release/ThinLTO canonical JSON and indexed class ownership'
