#!/usr/bin/env bash
# Benchmark list and build flags for benchmarks/run_language_comparison.sh.
# Every language uses exactly these values.

# CPU benchmarks (number:name)
BENCHMARKS="01:matrix_mult 02:sieve 03:binary_trees 04:fasta 05:nbody 06:revcomp 07:mandelbrot 08:lru_cache 09:json_serialize 10:http_echo 11:spectral_norm 12:fannkuch 13:great_circle 14:hyperbolic_pde 15:dft_spectrum 16:euler_totient 17:fibonacci 18:lru_same_map"

# Memory suite (benchmarks/memory/<name>/)
MEMORY_PROGRAMS="alloc_churn footprint rss_return arena steady_state"

# Normal release builds. Seen keeps every safety check on: --release plus
# --bounds-check (bounds checks are on by default; the flag makes it
# explicit), compiled with SEEN_INTERNAL_UNMIGRATED_TESTS unset.
SEEN_FLAGS="--release --bounds-check"
CPP_FLAGS="-O3 -flto -march=native -std=c++17"
RUST_FLAGS="-C opt-level=3 -C lto=fat -C target-cpu=native"
ZIG_FLAGS="-OReleaseSafe -lc"
