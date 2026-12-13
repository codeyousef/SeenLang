# Memory benchmark suite (Seen, Rust, C++, Zig)

Five small programs, each written four times (`<name>/<name>.seen`, `.rs`,
`.cpp`, `.zig`) with the same algorithm, sizes, PRNG, element layout
(Seen `Int` = `i64`, `Float` = `f64`) and the same checksum. Each version uses
its language's ordinary standard facilities; the header comment of every file
says which ones.

The goal is an honest comparison of memory behaviour, not a win for any
language. Where a language cannot express the workload idiomatically, or its
runtime behaves badly, the program does the idiomatic thing anyway and the
difference is documented here.

## Programs

| Program | What it measures | Size |
|---|---|---|
| `alloc_churn` | Throughput and RSS of small-object allocate/free churn | 100,000 live 32-byte objects, 20,000,000 free+allocate steps |
| `footprint` | RSS of an array of records, a hash map and an array of short strings | 10,000,000 records `{Int, Int, Float}`; 1,000,000 `Int -> Int` entries; 1,000,000 strings `"item-<i>"` |
| `rss_return` | Whether memory goes back to the OS after a large structure is freed | 4,000,000 heap nodes of 32 bytes + pointer array |
| `arena` | Arena (bump) allocation with bulk reset | 200 rounds x 250,000 nodes of 32 bytes (50,000,000 allocations, 8 MB live) |
| `steady_state` | Whether RSS stays flat in a bounded cache with continuous insert/evict | capacity 100,000, 50 rounds x 200,000 inserts (10,000,000 steps) |

`footprint` accepts an optional argument `structs`, `hashmap` or `strings` to
run one phase in a fresh process. Use the single-phase runs for per-structure
numbers: when all three run in one process, memory an earlier phase did not
return to the OS is reused by later phases and makes their deltas look smaller.

Shared conventions:

* PRNG: `rng = (rng * 48271) % 2147483647`, seed 42 (MINSTD). Checksums are
  folded modulo 1,000,000,007. No intermediate value exceeds 2^62, so no
  version depends on overflow wrapping.
* Every program runs its workload exactly once; there are no warm-up or timing
  loops. Wall time and peak RSS are measured externally.
* RSS is the second field of `/proc/self/statm` times 4 kB, read with
  `open`/`read` into a preallocated or stack buffer. No version allocates
  while measuring (see "Fairness caveats").
* Containers are pre-sized with the element count where the language has an
  API for it (`Vec::with_capacity`, `reserve`, `initCapacity`,
  `ensureTotalCapacity`, Seen `HashMap<K, V>(n)`). Seen `Array<T>` of class
  elements has no capacity constructor, so those Seen arrays grow by `push`.

## Output protocol

```
Metric <name>: <integer>     (zero or more, kB)
Checksum: <integer>          (exactly one, identical in all four languages)
```

| Program | Metrics |
|---|---|
| `alloc_churn` | `rss_before_kb`, `rss_live_kb`, `rss_end_kb`, `rss_after_free_kb` |
| `footprint` | `rss_baseline_kb`; per phase `rss_<phase>_kb`, `rss_<phase>_delta_kb` (vs. RSS just before the phase), `rss_after_<phase>_free_kb`, phase = `structs`, `hashmap`, `strings` |
| `rss_return` | `rss_before_kb`, `rss_peak_kb`, `rss_after_free_kb`, `rss_retained_kb` |
| `arena` | `rss_before_kb`, `rss_arena_kb` (last round, before reset), `rss_after_free_kb` |
| `steady_state` | `rss_before_kb`, `rss_round_NN_kb` for rounds 01, 05, 10, ..., 50, `rss_steady_min_kb` / `rss_steady_max_kb` over rounds 26-50, `rss_after_free_kb` |

Expected checksums: `alloc_churn` 752050847, `footprint` 316137395
(`structs` 629566547, `hashmap` 929909798, `strings` 756661064),
`rss_return` 35555963, `arena` 982838587, `steady_state` 764700903.

## Facilities per language

| | Seen | Rust | C++ | Zig |
|---|---|---|---|---|
| Small object | `class` instance, automatic drop (storing over a slot drops the old object) | `Box<T>` | `std::unique_ptr<T>` (new/delete) | `allocator.create/destroy`, `std.heap.c_allocator` |
| Array of records | `Array<Rec>` (pointers to heap objects) | `Vec<Rec>` | `std::vector<Rec>` | `std.ArrayList(Rec)` |
| Hash map | built-in `HashMap<Int, V>` | `std::collections::HashMap` (SipHash) | `std::unordered_map` | `std.AutoHashMap` (`footprint`), `std.array_hash_map.Auto` (`steady_state`) |
| Strings | `String`, `"item-" + i.toString()` | `String`, `format!` | `std::string`, `std::to_string` | `[]u8`, `bufPrint` + `allocator.dupe` |
| Arena | one `region` block per round (bump allocation, released when the block ends), safe code | `bumpalo::Bump::with_capacity(8 MiB)` | `std::pmr::monotonic_buffer_resource` over an 8 MiB buffer | `std.heap.ArenaAllocator` over `c_allocator`, `reset(.retain_capacity)` |

## Allocators

Rust (`System`), C++ (`operator new`) and Zig (`std.heap.c_allocator`) all
call glibc `malloc`/`free`. Differences between those three come from their
data structures, not from the allocator.

Seen is different for small objects. The Seen runtime
(`seen_runtime/seen_runtime.c`) serves class instances and short strings from
its own size-class pool allocator (1 MiB slabs obtained from glibc `malloc`,
per-class free lists, no per-object header), so a 32-byte node costs 32 bytes
in Seen and 48 bytes with glibc. Larger Seen allocations (array storage,
hash-map tables) come from glibc `malloc`. How much of the pool goes back to
the OS after a mass free is what `rss_return` measures; the report has the
numbers for the compiler under test.

## Seen-specific notes (compiler 0.23.0)

* The programs are ordinary safe 0.23.0 Seen: automatic drop, `T?` where null
  is meant, `unsafe` only around the libc calls that read
  `/proc/self/statm`. An early release before a measurement point is written
  as `x.free()` on the owner (the equivalent of Rust's `drop(x)`).
* **No contiguous array of structs.** `Array<Class>` and `Array<data struct>`
  both store 8-byte pointers to individually allocated objects, so the
  `footprint` structs phase costs 32 bytes per record instead of 24.
* **Arena.** `arena.seen` uses one `region` block per round. The nodes link to
  their predecessor by array index (`prev: Int`, same size as a pointer), and
  the `Array<ANode>` that owns them is allocated in the region too, an extra
  2 MB per round that the other versions do not have.
* **Strings.** `"item-" + i.toString()` makes a temporary digits string that
  is dropped at once; Rust's `format!` and C++'s `std::to_string` + `+` make
  one and two allocations respectively.
* **Type annotations.** `let statmPath: Int = str_to_cstr(...)` carries an
  annotation because the compiler's local type resolver does not know that
  intrinsic's result type (reported as a compiler bug).
* **`steady_state` (Seen 0.23.0 candidate 8):** removing a class value from a
  `HashMap<Int, Class>` and later dropping the map makes the runtime abort
  ("Seen pool release ..."). The program is the idiomatic one and is kept as
  is; the report shows the failure until the compiler is fixed.

## Fairness caveats

* **Allocator priming.** Every program allocates and frees one small heap
  object before the first measurement. With glibc 2.44, a process that has
  never called `free()` before building a large structure does not trim the
  heap when that structure is freed. Without priming, `rss_return` retained
  about 188 MB in C++ and Zig but about 0.1 MB in Rust, only because the Rust
  runtime happens to free something during start-up. With priming all three
  return the memory.
* **Measuring must not allocate.** An earlier draft read RSS with `fopen` in
  C++/Zig and `read_to_string` in Rust. Those small allocations changed
  whether glibc trimmed the heap (the Rust version then retained 187 MB). All
  versions now read into a fixed buffer.
* **glibc results depend on free order.** After the `footprint` hashmap phase
  C++ keeps about 35 MB resident while Rust and Zig return everything:
  `std::unordered_map` frees its nodes most-recent-first, which leaves cached
  chunks at the top of the heap and blocks trimming. This is real default
  behaviour, but it is a property of glibc plus destruction order, not of C++
  as a language.
* **Small-string optimisation.** All test strings fit libstdc++'s 15-byte
  inline buffer, so C++ needs 32 bytes per string and no heap allocation.
  Rust (24-byte `String` + heap chunk) and Zig (16-byte slice + heap chunk)
  allocate per string.
* **Zig substitutions.** `std.fmt.allocPrint` with `c_allocator` left about
  170 bytes resident per 10-byte string, so `footprint.zig` formats into a
  stack buffer and copies with `allocator.dupe`. `std.AutoHashMap` degrades
  badly under the `steady_state` insert/evict pattern (2 of 50 rounds took
  1.8 s; the full run did not finish in 120 s), so `steady_state.zig` uses
  `std.array_hash_map.Auto`, the standard insertion-ordered map.
* **Rust hashing.** `std::collections::HashMap` uses SipHash by default, which
  is slower than the integer hashes of the other three. That is the idiomatic
  default and is kept.
* **Arena capacity.** Rust and C++ are given 8 MiB up front. Zig's arena
  sizes itself during the first round and keeps that buffer; Seen's region
  is sized by the runtime.
* **Short runs.** `footprint` and `rss_return` finish in a fraction of a
  second. They are memory measurements; their wall times are not meaningful
  throughput numbers.
* `statm` RSS and the kernel's peak RSS (`ru_maxrss`) are accounted slightly
  differently, so an in-program sample can exceed the externally reported
  peak by a few hundred kB.

## Building and running

`benchmarks/run_language_comparison.sh` builds and runs the suite with the
CPU benchmarks (see `benchmarks/comparison/README.md`); `--only mem_` selects
only the memory suite. Seen is built with `--release --bounds-check`, Rust
with the Cargo profile in `Cargo.toml` (`RUSTFLAGS="-C target-cpu=native"`),
C++ with `g++ -O3 -flto -march=native -std=c++17`, Zig with
`zig build-exe -OReleaseSafe -lc`.
