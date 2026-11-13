#!/usr/bin/env bash
# Seen vs Rust vs C++ vs Zig: CPU benchmarks (17) and the memory suite (5).
#
# Builds every program with each language's normal release flags, runs each
# binary N times, records process wall time, peak RSS and the printed checksum,
# validates that checksums agree across languages, and writes
#   benchmarks/results/language_comparison.md
#   benchmarks/results/language_comparison.tsv
#   benchmarks/results/language_comparison_metrics.tsv   (in-program RSS metrics)
#
# Usage: benchmarks/run_language_comparison.sh [options]
#   --runs N          runs per binary (default 5; min and median are reported)
#   --timeout SECS    per-run timeout (default 600)
#   --only REGEX      only benchmarks whose name matches REGEX
#   --skip-build      reuse binaries from a previous invocation
#   --provisional     mark the report as provisional (machine was not quiet)
#   --no-fastmath     skip the supplementary "C++ -ffast-math" reference column
# Environment:
#   SEEN   Seen compiler (required: explicit fresh integrated compiler)
#
# Variants (columns):
#   seen       `seen compile --bounds-check`  safety checks on: the Seen result
#   rust       rustc -C opt-level=3 -C lto=fat -C target-cpu=native
#   cpp        g++ -O3 -march=native -flto -std=c++17
#   zig        zig build-exe -OReleaseSafe -lc
#   cpp-fm     cpp flags + -ffast-math (supplementary relaxed-FP reference only)
#
# Seen compiles run inside the hard memory scope required by this repository;
# benchmark runs happen outside it so the cgroup does not distort timing.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
cd "$ROOT"

RUNS=5
TIMEOUT=600
ONLY=""
SKIP_BUILD=0
PROVISIONAL=0
FASTMATH=1
while [ "$#" -gt 0 ]; do
    case "$1" in
        --runs) RUNS=$2; shift 2 ;;
        --timeout) TIMEOUT=$2; shift 2 ;;
        --only) ONLY=$2; shift 2 ;;
        --skip-build) SKIP_BUILD=1; shift ;;
        --provisional) PROVISIONAL=1; shift ;;
        --no-fastmath) FASTMATH=0; shift ;;
        -h|--help) sed -n '2,30p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

SEEN="${SEEN:?set SEEN to the fresh integrated compiler}"
[ -x "$SEEN" ] || { echo "compiler is not executable: $SEEN" >&2; exit 2; }
case "$RUNS" in
    ''|*[!0-9]*) echo "--runs requires an integer >= 5" >&2; exit 2 ;;
esac
[ "$RUNS" -ge 5 ] || { echo "at least five samples are required" >&2; exit 2; }
# shellcheck source=comparison/params.sh
source "$ROOT/benchmarks/comparison/params.sh"

WORK_REL=".seen/agent-tools/bench/lc"
WORK="$ROOT/$WORK_REL"
BIN="$WORK/bin"
LOG="$WORK/build.log"
RESULTS="$ROOT/benchmarks/results"
mkdir -p "$BIN" "$RESULTS" "$WORK/zig-cache" "$WORK/zig-gcache" "$WORK/cargo-target"

MEMORY_PROGRAMS="alloc_churn footprint rss_return arena steady_state"
VARIANTS="seen rust cpp zig"
[ "$FASTMATH" = "1" ] && VARIANTS="$VARIANTS cpp-fm"

selected() { [ -z "$ONLY" ] || [[ "$1" =~ $ONLY ]]; }

seen_compile() { # src out [flags...]
    local src=$1 out=$2
    shift 2
    scripts/run_with_project_artifacts.sh bench-language-comparison -- \
        scripts/run_in_hard_memory_scope.sh --label "FEL-3123 benchmark compile" \
        --timeout-secs 600 -- "$SEEN" compile "$src" "$out" "$@"
}

build_one() { # label out command...
    local label=$1 out=$2 status
    shift 2
    rm -f "$out"
    if "$@" >>"$LOG" 2>&1 && [ -x "$out" ]; then
        printf '  ok    %s\n' "$label"
    else
        status=$?
        case "$status" in
            124|125|126|137|143)
                echo "STOP: benchmark build resource/containment status $status; preserved $LOG" >&2
                exit "$status" ;;
        esac
        printf '  FAIL  %s (see %s)\n' "$label" "$LOG"
    fi
}

build_all() {
    : >"$LOG"
    echo "Building (log: $LOG)"
    local entry num name id
    for entry in $BENCHMARKS; do
        num=${entry%%:*}; name=${entry##*:}; id="${num}_${name}"
        selected "$id" || continue
        build_one "$id seen" "$BIN/${id}.seen" \
            seen_compile "benchmarks/production/${id}.seen" "$WORK_REL/bin/${id}.seen" --bounds-check
        # shellcheck disable=SC2086
        build_one "$id rust" "$BIN/${id}.rust" \
            rustc $RUST_FLAGS -o "$BIN/${id}.rust" "benchmarks/rust_production/src/bin/${id}.rs"
        # shellcheck disable=SC2086
        build_one "$id cpp" "$BIN/${id}.cpp" \
            g++ $CPP_FLAGS "benchmarks/comparison/cpp/${id}.cpp" -o "$BIN/${id}.cpp" -lm
        if [ "$FASTMATH" = "1" ]; then
            # shellcheck disable=SC2086
            build_one "$id cpp-fm" "$BIN/${id}.cpp-fm" \
                g++ $CPP_FLAGS -ffast-math "benchmarks/comparison/cpp/${id}.cpp" -o "$BIN/${id}.cpp-fm" -lm
        fi
        # shellcheck disable=SC2086
        build_one "$id zig" "$BIN/${id}.zig" \
            zig build-exe $ZIG_FLAGS "-femit-bin=$BIN/${id}.zig" --cache-dir "$WORK/zig-cache" \
            --global-cache-dir "$WORK/zig-gcache" "benchmarks/comparison/zig/${id}.zig"
    done

    local need_mem=0
    for name in $MEMORY_PROGRAMS; do selected "mem_${name}" && need_mem=1; done
    if [ "$need_mem" = "1" ]; then
        # The memory suite's Rust programs are a Cargo project (the arena test
        # uses the bumpalo crate); profile: opt-level 3, fat LTO.
        if RUSTFLAGS="-C target-cpu=native" CARGO_TARGET_DIR="$WORK/cargo-target" \
            cargo build --offline --release --manifest-path benchmarks/memory/Cargo.toml >>"$LOG" 2>&1; then
            echo "  ok    memory suite cargo build"
        else
            echo "  FAIL  memory suite cargo build (see $LOG)"
        fi
    fi
    for name in $MEMORY_PROGRAMS; do
        id="mem_${name}"
        selected "$id" || continue
        local dir="benchmarks/memory/${name}"
        build_one "$id seen" "$BIN/${id}.seen" \
            seen_compile "$dir/${name}.seen" "$WORK_REL/bin/${id}.seen" --bounds-check
        build_one "$id rust" "$BIN/${id}.rust" \
            cp "$WORK/cargo-target/release/${name}" "$BIN/${id}.rust"
        # shellcheck disable=SC2086
        build_one "$id cpp" "$BIN/${id}.cpp" \
            g++ $CPP_FLAGS "$dir/${name}.cpp" -o "$BIN/${id}.cpp"
        # shellcheck disable=SC2086
        build_one "$id zig" "$BIN/${id}.zig" \
            zig build-exe $ZIG_FLAGS "-femit-bin=$BIN/${id}.zig" --cache-dir "$WORK/zig-cache" \
            --global-cache-dir "$WORK/zig-gcache" "$dir/${name}.zig"
    done
    rm -f "$BIN"/*.o
}

[ "$SKIP_BUILD" = "1" ] || build_all

# GNU time is preferred for peak RSS; without it a tiny C launcher reads the
# same wait4() ru_maxrss counter.
MEASURE="$WORK/measure_child"
if [ ! -x /usr/bin/time ]; then
    cc -O2 -o "$MEASURE" "$ROOT/benchmarks/harness/measure_child.c"
fi
export LC_MEASURE="$MEASURE"

export LC_ROOT="$ROOT" LC_BIN="$BIN" LC_RESULTS="$RESULTS" LC_RUNS="$RUNS" LC_TIMEOUT="$TIMEOUT"
export LC_ONLY="$ONLY" LC_PROVISIONAL="$PROVISIONAL" LC_VARIANTS="$VARIANTS" LC_SEEN="$SEEN"
export LC_BENCHMARKS="$BENCHMARKS" LC_MEMORY="$MEMORY_PROGRAMS"
export LC_RUST_FLAGS="$RUST_FLAGS" LC_CPP_FLAGS="$CPP_FLAGS" LC_ZIG_FLAGS="$ZIG_FLAGS"
exec python3 -I "$ROOT/benchmarks/harness/language_comparison.py"
