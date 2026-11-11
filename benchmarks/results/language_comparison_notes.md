## Notes and interpretation

These notes are written by hand and appended to the generated report. Ratios
quoted here are approximate; the tables above are authoritative.

### How to read the Seen columns

"Seen" is compiled with `--bounds-check`: safety checks are on, and this is the
result that counts. "Seen (before safety work)" is the 0.23.0-dev default
without those checks and is shown only so the cost of the checks is visible.
On these programs the checks cost little: most benchmarks are within noise,
and the sieve is the one place where a difference shows up.

### Things that are not symmetric

1. **Floating point.** Seen emits LLVM `fast` flags on floating-point
   operations by default. Rust, C++ and Zig were built with strict IEEE
   semantics, as their normal release flags do. This is why Seen is far ahead
   of Rust and Zig on Spectral Norm (the row sums vectorize once
   reassociation is allowed) and ahead on Great Circle and DFT. The
   `C++ -ffast-math` column gives another compiler the same licence: with it,
   C++ matches Seen on Spectral Norm and Great Circle and is several times
   faster than Seen on DFT. Seen's floating-point wins should be read as
   "Seen defaults to fast-math", not as better code generation.
2. **Compiler backends.** Seen, Rust and Zig all use LLVM; C++ was built with
   GCC. Matrix Multiply shows it: GCC is about 4.6x faster than all three
   LLVM-based languages on the same source-level loop nest, with or without
   `-ffast-math`.
3. **Zig** targets the host CPU by default and `ReleaseFast` removes its
   safety checks. Rust keeps bounds checks. C++ `operator[]` has none.
4. **Allocators.** Seen class instances and strings up to 80 bytes come from
   the runtime's size-class pool (1 MiB slabs taken from glibc malloc, no
   per-object header). Rust, C++ and Zig (`std.heap.c_allocator`) use glibc
   malloc directly.

### Where Seen loses, and the likely reason

- **HTTP echo and JSON serialize (about 10-20x and 2-4x slower; 150-230 MB
  against 2-4 MB).** `StringBuilder` is a list of string parts. `appendInt`
  and `appendFloat` allocate a small string per call, `toString()` allocates
  and copies the result, and `clear()` does not release the number parts, so
  memory grows with the number of objects. The other languages format into
  one reused contiguous buffer. Part of the gap is the benchmark's definition
  (Seen must call `toString()` to obtain contiguous bytes), most of it is the
  library design.
- **LRU cache (similar speed to Rust and Zig, slower than C++; about 5x the
  memory).** The built-in `HashMap` counts tombstones towards its load factor
  and doubles even when almost every slot is a tombstone, so the table keeps
  growing under insert/remove churn. The memory suite's `steady_state` shows
  the same thing over time: Rust, C++ and Zig are flat after the first round,
  Seen steps up from 10 MB to about 150 MB over 50 rounds.
- **Returning memory to the OS.** The pool never releases slabs.
  `rss_return` keeps about 125 MB resident after everything is freed, where
  the other three return to their baseline. `HashMap` storage cannot be freed
  at all (`free()` releases only the header).
- **Freeing many objects.** Freeing 10M pool objects takes seconds
  (`footprint[structs]`, `rss_return`), against tens of milliseconds for
  glibc free. The cause has not been isolated; `seen_pool_free` walks the
  slab list, which fits the superlinear growth observed.
- **Array of records.** `Array<Class>` is an array of pointers to pool
  objects: 32 bytes per 24-byte record against 24 in the other languages
  (`footprint[structs]`, about 1.4x).
- **Reverse complement, allocation churn.** Seen is 1.2-1.5x slower; not
  investigated.
- **Matrix multiply against C++.** See "Compiler backends" above; Seen is
  level with Rust and Zig.

### Where Seen does well

- Small-object memory: a 32-byte node costs 32 bytes in the pool against 48
  with glibc malloc, so `rss_return` peaks at about 155 MB against 215 MB and
  1M short strings take the least memory together with C++ (whose strings all
  fit the small-string buffer).
- Arena allocation is level with bumpalo and `std::pmr` and ahead of Zig's
  `ArenaAllocator`.
- Fasta, N-body (against Rust and C++), integer loops (Euler totient,
  Fibonacci, Fannkuch, Mandelbrot, sieve) are level with or ahead of the
  others.

### Decisions a reader should know about

- **Binary Trees in Seen uses plain child references plus a leaf flag**, so a
  node is 24 bytes against 16 elsewhere. The obvious
  `Option<TreeNode>` fields were measured first and rejected: each `Some(...)`
  is a separate heap box that is never released, and that version peaked at
  3.4 GB and took about 10 s against 1.1-1.5 s for the others. Nullable
  `TreeNode?` fields crashed at run time.
- **Fannkuch uses 64-bit permutation arrays in every language**, following
  the rule that arrays use Seen's native `Int` width everywhere. The
  alternative, 32-bit everywhere, was measured in Seen: `Array<Int32>` made
  the Seen program about 4x slower (8 s against 2 s). That is a Seen
  weakness this table does not show.
- **Mandelbrot is 4096 x 4096.** With a 4000 grid the integer checksum
  depended on whether the compiler fused `x_min + x * x_scale` into one FMA
  (Seen and GCC did, Rust and Zig did not).
- **HTTP echo responses carry a sequence number**; with identical responses
  the loop body was constant and at risk of being hoisted.
- **DFT checksum** takes the phase only of bins that carry signal; the phase
  of rounding-noise bins differed between maths libraries.
- **JSON floats** are `id * 0.125`, exact in binary, so every formatter
  prints the same six digits.
- **Memory suite priming.** Every memory program allocates and frees one
  small object before measuring. On glibc 2.44 a process that has never
  called `free()` before building a large structure does not trim its heap
  when the structure is freed; without priming Rust returned memory and C++
  and Zig did not, only because Rust's runtime frees something at start-up.
- **Memory suite deviations:** Zig `steady_state` uses
  `std.array_hash_map.Auto` because `std.AutoHashMap` did not finish that
  insert/remove workload in 120 s; Zig `footprint` builds strings with
  `bufPrint` + `dupe`; C++ keeps about 35 MB after freeing its
  `unordered_map` (glibc behaviour, not isolated); Rust uses the default
  SipHash hasher; Seen frees strings through the runtime's
  `seen_string_release_owned`, because `String` has no destructor in
  0.23.0-dev and plain Seen code would leak them; Seen's arena is the
  `seen_arena_*` runtime API because `region` blocks did not link.
- **Short programs.** `footprint` and `rss_return` finish in 0.05-0.2 s in
  Rust, C++ and Zig; their wall times are not throughput measurements.
- **Peak RSS** comes from `wait4()` `ru_maxrss` through a small C launcher,
  because `/usr/bin/time` is not installed on this machine. It is the same
  kernel counter.

### Not made fair

- JSON serialize and HTTP echo compare a reused contiguous buffer with Seen's
  part-list builder plus `toString()`. No formulation was found that is both
  idiomatic in Seen and identical in work.
- Floating-point benchmarks compare Seen's fast-math default with strict
  builds. A strict Seen build would be the fair comparison; the compiler has
  no documented switch for it.
