#!/usr/bin/env bash
# Seen vs Rust vs C++ vs Zig: CPU benchmarks (18) and the memory suite (5).
#
# Builds every program with each language's normal release flags, runs each
# binary N times, records process wall time, peak RSS, RSS left at exit and
# the printed checksum, validates that checksums agree across languages, and
# writes
#   benchmarks/results/language_comparison.md           (the report page)
#   benchmarks/results/language_comparison.tsv          (one row per program and build)
#   benchmarks/results/language_comparison_metrics.tsv  (in-program RSS metrics)
#
# Final timing run (one command, on a quiet machine):
#   benchmarks/run_language_comparison.sh --seen /abs/path/to/seen
# Correctness run (one run per binary, checksums and memory only; writes
# language_comparison_check.{md,tsv} and leaves the timing report alone):
#   benchmarks/run_language_comparison.sh --seen /abs/path/to/seen --check
#
# Options:
#   --seen PATH       Seen compiler (or env SEEN; required)
#   --runs N          runs per binary (default 5, minimum 5; min and median reported)
#   --check           correctness run: one run per binary, timings not reported as results
#   --timeout SECS    per-run timeout (default 600)
#   --only REGEX      only programs whose name matches REGEX (e.g. '^(03|08)_|mem_arena')
#   --jobs N          parallel builds, 1..4 (default 4)
#   --memory-max M    systemd MemoryMax for every build scope (default 10G)
#   --skip-build      reuse binaries from a previous invocation
#   --provisional     mark the report as provisional (machine was not quiet)
#   --no-fastmath     skip the supplementary "C++ -ffast-math" reference column
#
# Variants (columns):
#   seen       seen compile $SEEN_FLAGS (params.sh): release build, safety checks on
#   rust       rustc $RUST_FLAGS
#   cpp        g++ $CPP_FLAGS
#   zig        zig build-exe $ZIG_FLAGS
#   cpp-fm     cpp flags + -ffast-math (supplementary relaxed-FP reference only)
#
# Every build runs in its own `systemd-run --user --scope` with
# MemoryMax=<memory-max> and no swap; Seen builds also run inside
# scripts/run_with_project_artifacts.sh with SEEN_INTERNAL_UNMIGRATED_TESTS
# removed. Benchmark runs happen outside the scopes so the cgroup does not
# distort timing. A bounds probe built with the Seen flags must trap, or the
# run stops: the Seen numbers are only reported with checks on.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
cd "$ROOT"

RUNS=5
TIMEOUT=600
ONLY=""
SKIP_BUILD=0
PROVISIONAL=0
FASTMATH=1
CHECK=0
JOBS=4
MEMORY_MAX=10G
SEEN="${SEEN:-}"
while [ "$#" -gt 0 ]; do
    case "$1" in
        --seen) SEEN=$2; shift 2 ;;
        --runs) RUNS=$2; shift 2 ;;
        --check) CHECK=1; shift ;;
        --timeout) TIMEOUT=$2; shift 2 ;;
        --only) ONLY=$2; shift 2 ;;
        --jobs) JOBS=$2; shift 2 ;;
        --memory-max) MEMORY_MAX=$2; shift 2 ;;
        --skip-build) SKIP_BUILD=1; shift ;;
        --provisional) PROVISIONAL=1; shift ;;
        --no-fastmath) FASTMATH=0; shift ;;
        -h|--help) sed -n '2,42p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

[ -n "$SEEN" ] || { echo "pass --seen /abs/path/to/seen (or set SEEN)" >&2; exit 2; }
case "$SEEN" in /*) ;; *) SEEN="$(cd "$(dirname "$SEEN")" && pwd -P)/$(basename "$SEEN")" ;; esac
[ -x "$SEEN" ] || { echo "compiler is not executable: $SEEN" >&2; exit 2; }
case "$RUNS" in ''|*[!0-9]*) echo "--runs requires an integer" >&2; exit 2 ;; esac
if [ "$CHECK" = "1" ]; then
    RUNS=1
else
    [ "$RUNS" -ge 5 ] || { echo "at least five samples are required (use --check for a correctness run)" >&2; exit 2; }
fi
case "$JOBS" in 1|2|3|4) ;; *) echo "--jobs must be 1..4" >&2; exit 2 ;; esac
# shellcheck source=comparison/params.sh
source "$ROOT/benchmarks/comparison/params.sh"

WORK_REL=".seen/agent-tools/bench/lc"
WORK="$ROOT/$WORK_REL"
BIN="$WORK/bin"
LOGS="$WORK/logs"
RESULTS="$ROOT/benchmarks/results"
mkdir -p "$BIN" "$LOGS" "$RESULTS" "$WORK/zig-cache" "$WORK/zig-gcache" "$WORK/cargo-target"

VARIANTS="seen rust cpp zig"
[ "$FASTMATH" = "1" ] && VARIANTS="$VARIANTS cpp-fm"

selected() { [ -z "$ONLY" ] || [[ "$1" =~ $ONLY ]]; }

capped() { systemd-run --user --scope -q -p "MemoryMax=$MEMORY_MAX" -p MemorySwapMax=0 -- "$@"; }

seen_compile() { # src out
    capped "$ROOT/scripts/run_with_project_artifacts.sh" bench-language-comparison -- \
        timeout -k 10 900 env -u SEEN_INTERNAL_UNMIGRATED_TESTS \
        SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages" \
        "$SEEN" compile "$1" "$2" $SEEN_FLAGS
}

# build_one <label> <out> <command...>: runs in the background, at most JOBS
# at a time; the result line is printed when it finishes.
build_one() {
    local label=$1 out=$2
    shift 2
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n || true; done
    (
        log="$LOGS/${label// /_}.log"
        rm -f "$out"
        if "$@" >"$log" 2>&1 && [ -x "$out" ]; then
            printf '  ok    %s\n' "$label"
        else
            printf '  FAIL  %s (see %s)\n' "$label" "$log"
        fi
    ) &
}

build_all() {
    rm -f "$LOGS"/*.log
    echo "Building ($JOBS in parallel, logs: $LOGS)"
    local entry num name id dir
    build_one "bounds_probe seen" "$BIN/bounds_probe.seen" \
        seen_compile benchmarks/harness/bounds_probe.seen "$WORK_REL/bin/bounds_probe.seen"
    for entry in $BENCHMARKS; do
        num=${entry%%:*}; name=${entry##*:}; id="${num}_${name}"
        selected "$id" || continue
        build_one "$id seen" "$BIN/${id}.seen" \
            seen_compile "benchmarks/production/${id}.seen" "$WORK_REL/bin/${id}.seen"
        # shellcheck disable=SC2086
        build_one "$id rust" "$BIN/${id}.rust" \
            capped timeout 900 rustc $RUST_FLAGS -o "$BIN/${id}.rust" "benchmarks/rust_production/src/bin/${id}.rs"
        # shellcheck disable=SC2086
        build_one "$id cpp" "$BIN/${id}.cpp" \
            capped timeout 900 g++ $CPP_FLAGS "benchmarks/comparison/cpp/${id}.cpp" -o "$BIN/${id}.cpp" -lm
        if [ "$FASTMATH" = "1" ]; then
            # shellcheck disable=SC2086
            build_one "$id cpp-fm" "$BIN/${id}.cpp-fm" \
                capped timeout 900 g++ $CPP_FLAGS -ffast-math "benchmarks/comparison/cpp/${id}.cpp" -o "$BIN/${id}.cpp-fm" -lm
        fi
        # shellcheck disable=SC2086
        build_one "$id zig" "$BIN/${id}.zig" \
            capped timeout 900 zig build-exe $ZIG_FLAGS "-femit-bin=$BIN/${id}.zig" --cache-dir "$WORK/zig-cache" \
            --global-cache-dir "$WORK/zig-gcache" "benchmarks/comparison/zig/${id}.zig"
    done

    local need_mem=0
    for name in $MEMORY_PROGRAMS; do selected "mem_${name}" && need_mem=1; done
    if [ "$need_mem" = "1" ]; then
        # The memory suite's Rust programs are a Cargo project (the arena test
        # uses the bumpalo crate); profile: opt-level 3, fat LTO.
        build_one "memory suite cargo" "$WORK/cargo-target/release/alloc_churn" \
            capped timeout 1800 env RUSTFLAGS="-C target-cpu=native" CARGO_TARGET_DIR="$WORK/cargo-target" \
            cargo build --offline --release --manifest-path benchmarks/memory/Cargo.toml
    fi
    for name in $MEMORY_PROGRAMS; do
        id="mem_${name}"
        selected "$id" || continue
        dir="benchmarks/memory/${name}"
        build_one "$id seen" "$BIN/${id}.seen" \
            seen_compile "$dir/${name}.seen" "$WORK_REL/bin/${id}.seen"
        # shellcheck disable=SC2086
        build_one "$id cpp" "$BIN/${id}.cpp" \
            capped timeout 900 g++ $CPP_FLAGS "$dir/${name}.cpp" -o "$BIN/${id}.cpp"
        # shellcheck disable=SC2086
        build_one "$id zig" "$BIN/${id}.zig" \
            capped timeout 900 zig build-exe $ZIG_FLAGS "-femit-bin=$BIN/${id}.zig" --cache-dir "$WORK/zig-cache" \
            --global-cache-dir "$WORK/zig-gcache" "$dir/${name}.zig"
    done
    wait
    for name in $MEMORY_PROGRAMS; do
        id="mem_${name}"
        selected "$id" || continue
        rm -f "$BIN/${id}.rust"
        if [ -x "$WORK/cargo-target/release/${name}" ]; then
            cp "$WORK/cargo-target/release/${name}" "$BIN/${id}.rust"
        else
            echo "  FAIL  $id rust (cargo build)"
        fi
    done
    rm -f "$BIN"/*.o
}

[ "$SKIP_BUILD" = "1" ] || build_all

# The Seen numbers only count with the safety checks on: the probe, built
# with the same flags, must stop on its out-of-bounds read.
PROBE_OUT="$WORK/bounds_probe.out"
if [ ! -x "$BIN/bounds_probe.seen" ]; then
    echo "STOP: the Seen bounds probe did not build; see $LOGS" >&2
    exit 1
fi
set +e
timeout 60 "$BIN/bounds_probe.seen" >"$PROBE_OUT" 2>&1
probe_status=$?
set -e
if [ "$probe_status" -eq 0 ] || grep -q UNCHECKED "$PROBE_OUT" || ! grep -qi 'out of bounds' "$PROBE_OUT"; then
    echo "STOP: Seen built with '$SEEN_FLAGS' did not trap an out-of-bounds read:" >&2
    cat "$PROBE_OUT" >&2
    exit 1
fi
PROBE_LINE="$(grep -i -m1 'out of bounds' "$PROBE_OUT" | sed "s#$ROOT/##g")"

# Every run goes through a small launcher that reads wait4() ru_maxrss and
# the RSS at the exit stop (ptrace PTRACE_O_TRACEEXIT).
MEASURE="$WORK/measure_child"
cc -O2 -o "$MEASURE" "$ROOT/benchmarks/harness/measure_child.c"

export LC_ROOT="$ROOT" LC_BIN="$BIN" LC_RESULTS="$RESULTS" LC_RUNS="$RUNS" LC_TIMEOUT="$TIMEOUT"
export LC_ONLY="$ONLY" LC_PROVISIONAL="$PROVISIONAL" LC_VARIANTS="$VARIANTS" LC_SEEN="$SEEN"
export LC_BENCHMARKS="$BENCHMARKS" LC_MEMORY="$MEMORY_PROGRAMS" LC_CHECK="$CHECK"
export LC_SEEN_FLAGS="$SEEN_FLAGS" LC_RUST_FLAGS="$RUST_FLAGS" LC_CPP_FLAGS="$CPP_FLAGS" LC_ZIG_FLAGS="$ZIG_FLAGS"
export LC_MEASURE="$MEASURE" LC_PROBE="$PROBE_LINE (exit status $probe_status)"
exec python3 -I "$ROOT/benchmarks/harness/language_comparison.py"
