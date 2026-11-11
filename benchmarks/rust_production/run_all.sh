#!/bin/bash
# Build and run all 17 Rust production benchmarks, one at a time.
# Same flags as the language comparison; build output goes under
# .seen/agent-tools/bench/rust at the repository root, never inside benchmarks/.

set -e
cd "$(dirname "$0")"
BUILD_DIR="${BUILD_DIR:-$(git rev-parse --show-toplevel)/.seen/agent-tools/bench/rust}"
mkdir -p "$BUILD_DIR"

echo "=== Rust Production Benchmarks ==="
for src in src/bin/[0-9][0-9]_*.rs; do
    bench="$(basename "$src" .rs)"
    rustc -C opt-level=3 -C lto=fat -C target-cpu=native \
        -o "$BUILD_DIR/$bench" "$src"
    echo ""
    echo "=== $bench ==="
    timeout 300 "$BUILD_DIR/$bench"
done
