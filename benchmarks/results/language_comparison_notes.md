## Method

- **Same work everywhere.** Each benchmark is one program per language with
  the same algorithm, parameters, PRNG, integer widths (Seen `Int` = 64-bit
  everywhere, `Float` = `f64`), tree depth and allocation pattern as the Seen
  reference. Every program performs its workload exactly once and prints one
  `Checksum:` line; the runner refuses to report a build whose checksum
  differs (integers exactly, floating-point sums within 1e-9 relative).
- **Normal release builds.** Seen `--release --bounds-check` with every
  safety rule on (the run is refused unless a bounds probe built with the same
  flags traps); Rust `-C opt-level=3 -C lto=fat -C target-cpu=native`; C++
  `g++ -O3 -flto -march=native -std=c++17`; Zig `-OReleaseSafe`. Strict
  floating point in all four primary columns. The `C++ -ffast-math` column is
  a reference only and is excluded from every comparison.
- **What is measured.** Whole-process wall time, peak resident memory
  (`ru_maxrss`) and leftover memory (anonymous resident memory at the exit
  stop), for every run; minimum and median of N runs, the languages
  interleaved inside each round, every child pinned to CPU 2. The memory suite
  also prints in-program RSS samples at fixed points.
- **Two LRU benchmarks.** `08_lru_cache` uses each language's standard hash
  map (a library comparison: Rust's default SipHash is slower than the integer
  hashes of the others, by design of its standard library). `18_lru_same_map`
  runs the identical open-addressing table in all four languages (a language
  comparison on the same code).
- **Reading the results.** "Where Rust, C++ or Zig beat Seen" lists every
  measure in which a rival is more than 5% better. Builds that fail or print a
  wrong checksum are listed as failures, never dropped.

## Known asymmetries

- C++ `operator[]` is unchecked; Seen, Rust and Zig (`ReleaseSafe`) check
  indexing.
- C++ is compiled by GCC; Seen, Rust and Zig use LLVM.
- Seen class instances and short strings come from the runtime's size-class
  pool allocator; Rust, C++ and Zig use glibc `malloc` directly. Allocator
  behaviour (per-object overhead, memory returned to the OS) is part of each
  language's default and is reported as measured.
- Seen `Array<Class>` stores pointers to individually allocated objects; there
  is no contiguous array of structs. Rust `Vec<T>`, C++ `std::vector<T>` and
  Zig `ArrayList(T)` store the records inline (memory suite `footprint`).
- The Seen arena program uses a `region` block whose owning array lives in the
  region (an extra 2 MB per round); see `benchmarks/memory/README.md`.
- Programs that a compiler cannot build or run correctly are shown as such.
  The compiler defects behind Seen failures are reported separately; the
  benchmark sources are not changed to avoid them unless the change is the
  idiomatic way to write the program.

## History

`language_comparison_notes_before_memory_safety.md` records earlier compiler
behaviour and must not be quoted as current results.
