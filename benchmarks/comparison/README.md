# Seen vs Rust, C++ and Zig

One runner builds and measures everything. The final timing run is one
command on a quiet machine:

```bash
benchmarks/run_language_comparison.sh --seen /absolute/path/to/seen      # 5 runs per binary
benchmarks/run_language_comparison.sh --seen /abs/seen --check           # correctness run, 1 run each
benchmarks/run_language_comparison.sh --seen /abs/seen --runs 9 --only '^(03|08)_'
```

It writes `benchmarks/results/language_comparison.md` (the report page),
`language_comparison.tsv` (one row per benchmark and build) and
`language_comparison_metrics.tsv` (in-program RSS metrics of the memory suite).
A `--check` run writes the same files with a `_check` suffix and leaves the
timing report alone. Interpretation that is not generated lives in
`benchmarks/results/language_comparison_notes.md` and is appended to the report.

## Sources

| Language | CPU benchmarks (18) | Memory suite (5) |
|---|---|---|
| Seen | `benchmarks/production/NN_name.seen` (the reference) | `benchmarks/memory/<name>/<name>.seen` |
| Rust | `benchmarks/rust_production/src/bin/NN_name.rs` | `benchmarks/memory/<name>/<name>.rs` (+ `Cargo.toml`, bumpalo) |
| C++ | `benchmarks/comparison/cpp/NN_name.cpp` | `benchmarks/memory/<name>/<name>.cpp` |
| Zig | `benchmarks/comparison/zig/NN_name.zig` (Zig 0.17) | `benchmarks/memory/<name>/<name>.zig` |

## Builds

| Column | Command |
|---|---|
| Seen | `seen compile <src> <out> --release --bounds-check`, `SEEN_INTERNAL_UNMIGRATED_TESTS` unset |
| Rust | `rustc -C opt-level=3 -C lto=fat -C target-cpu=native` |
| C++ | `g++ -O3 -flto -march=native -std=c++17` |
| Zig | `zig build-exe -OReleaseSafe -lc` (targets the host CPU by default) |
| C++ -ffast-math | C++ flags plus `-ffast-math`, reference only |

Flags are defined in `params.sh`.

## Protocol

- Every program performs its workload exactly once and prints one
  `Checksum: <value>` line. There are no warm-ups, internal timers or repeated
  iterations inside the programs.
- The runner requires an explicit Seen compiler (`--seen`) and at least five
  samples (except `--check`). It pins every measured child to CPU 2 and records
  affinity, source commit, compiler hash and start/end load averages.
- Builds run at most four at a time, each in a `systemd-run --user --scope`
  capped at 10G (`--memory-max`) with no swap. Runs happen outside the scopes.
- Before measuring, the runner builds `benchmarks/harness/bounds_probe.seen`
  with the Seen flags and stops unless it traps its out-of-bounds read: the
  Seen numbers are only reported with safety checks on.
- The runner starts each binary N times (default 5), interleaving the builds
  within each round, through `benchmarks/harness/measure_child.c`, and records
  for every run: process wall time, peak RSS (`wait4` `ru_maxrss`, the counter
  `/usr/bin/time -v` prints) and leftover memory (VmRSS and RssAnon read at the
  ptrace exit stop, after the program's last instruction and before its memory
  is unmapped). It reports minimum and median.
- Checksums must agree across all builds: integers exactly, floating-point
  sums within 1e-9 relative. Only the supplementary `-ffast-math` column may
  reassociate sums; all four primary columns use strict floating point.

## Parity rules

- Same algorithm, control flow, PRNG, parameters and allocation pattern as the
  Seen reference.
- Same data widths: Seen `Int` is 64-bit, so integer arrays are `int64_t` /
  `i64` everywhere (including the Fannkuch permutation arrays and the sieve
  flags); `Float` is `double` / `f64`.
- Ordinary safe, idiomatic code in every language: no unchecked indexing, no
  manual SIMD, no threads, no per-function fast-math attributes.
- LRU cache: `08_lru_cache` uses each language's standard hash map (Seen
  built-in `HashMap<Int, Int>`, Rust `std::collections::HashMap` with the
  default SipHash hasher, C++ `std::unordered_map`, Zig `std.AutoHashMap`):
  it compares the libraries. `18_lru_same_map` runs the identical program with
  the same hand-written open-addressing table (2^18 slots, multiplicative hash,
  linear probing, backward-shift removal) in all four languages: it compares
  the languages on the same code. Both print the same checksum.
- Binary Trees builds real trees: one heap allocation per node from the
  language's default allocator, two owning child links per node.

## Benchmarks

| # | Name | Parameters | Checksum |
|---|---|---|---|
| 01 | Matrix multiply | 1024 x 1024, block 64, one multiply | sum of C |
| 02 | Sieve | limit 10M, 10 repetitions | prime count + prime sum |
| 03 | Binary trees | depth 4..18 | nodes counted |
| 04 | Fasta | n = 5M (50M symbols) | sum of symbols |
| 05 | N-body | 20M steps | final energy |
| 06 | Reverse complement | 5M symbols, 50 passes | sampled symbols + final sum |
| 07 | Mandelbrot | 4096 x 4096, 100 iterations | total iterations |
| 08 | LRU cache | 10M operations, capacity 100K, 200,003 keys | sum of values hit |
| 09 | JSON serialize | 5M objects | length + one byte per object |
| 10 | HTTP echo | 20M responses | length + one byte per response |
| 11 | Spectral norm | N = 5500 | norm |
| 12 | Fannkuch | N = 11 | checksum * 1000 + max flips |
| 13 | Great circle | 20M pairs | total distance |
| 14 | Hyperbolic PDE | grid 10,000, 4000 steps | grid sum |
| 15 | DFT spectrum | N = 8192 | log/sqrt of power, phase of real peaks |
| 16 | Euler totient | 1..10,000 | sum of phi |
| 17 | Fibonacci | 4 x 10^9 terms | wrapping sum |
| 18 | LRU cache, same map | as 08, identical open-addressing table in every language | sum of values hit |

The memory suite is described in `benchmarks/memory/README.md`.

## Known asymmetries

These are stated in the report as well.

1. Seen, Rust, C++ and Zig use strict floating point in the primary comparison.
   Seen and Zig (`ReleaseSafe`) check array bounds and Rust checks slice
   indexing; C++ `operator[]` is unchecked.
   The supplementary `C++ -ffast-math` column has different numerical permissions
   and cannot support a like-for-like performance claim. Zig uses `ReleaseSafe`.
2. JSON and HTTP echo use each language's idiomatic zero-copy access: Seen
   reads its `StringBuilder` buffer through `view()` and `byteAt()`, as Rust,
   C++ and Zig read their reused buffers. (Before FEL-3123 Seen's builder was
   a list of parts and had to copy each result with `toString()`.)
3. Seen class instances and short strings come from the runtime's size-class
   pool; the other languages use glibc malloc directly.
4. Seen's backend is LLVM (as are Rust's and Zig's); C++ is built with GCC.
