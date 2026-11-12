#!/usr/bin/env bash
# FEL-3120 benchmark: build and discard a one-million-node tree inside a
# region against heap allocation with per-node frees. Not a gate.
# Usage: run_region_tree_vs_heap.sh <compiler> [extra compile flags...]
# Run from the repository root; the compiler path must be inside the checkout.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
COMPILER="${1:?usage: run_region_tree_vs_heap.sh <compiler> [flags...]}"
shift
SOURCE="$ROOT_DIR/benchmarks/microbenchmarks/region_tree_vs_heap.seen"
WORK="$ROOT_DIR/.seen/agent-tools/region-tree-bench"
mkdir -p "$WORK"
cp "$SOURCE" "$WORK/tree_region.seen"
# The heap variant is the same program with the mode constant flipped.
awk '/^fun benchUsesRegion\(\)/ { flip = 1 }
     flip && /return 1/ { sub(/return 1/, "return 0"); flip = 0 }
     { print }' "$SOURCE" >"$WORK/tree_heap.seen"
cmp -s "$WORK/tree_region.seen" "$WORK/tree_heap.seen" &&
    { echo "FAIL: could not derive the heap variant" >&2; exit 1; }

cd "$ROOT_DIR"
for mode in region heap; do
    scripts/run_with_project_artifacts.sh region-tree-bench -- \
        scripts/run_in_hard_memory_scope.sh --label "region tree bench $mode" \
        --timeout-secs 900 -- "$COMPILER" compile \
        ".seen/agent-tools/region-tree-bench/tree_$mode.seen" \
        ".seen/agent-tools/region-tree-bench/tree_$mode" --no-cache "$@" \
        >"$WORK/compile_$mode.log" 2>&1 ||
        { tail -n 30 "$WORK/compile_$mode.log" >&2; echo "FAIL: compile $mode" >&2; exit 1; }
done
for mode in region heap; do
    echo "== $mode"
    python3 -I - "$WORK/tree_$mode" <<'PY'
import resource, subprocess, sys, time
start = time.monotonic()
status = subprocess.call([sys.argv[1]])
wall = time.monotonic() - start
peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
print(f"wall_s={wall:.3f} max_rss_kb={peak} exit={status}")
PY
done
