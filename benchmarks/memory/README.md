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
return to the OS is reused by later phases and makes their deltas look smaller
(in Seen the all-phases strings delta is 15.6 MB, the true single-phase value
is 31.3 MB).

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
  `ensureTotalCapacity`, Seen `HashMap<K, V>(n)`). Seen `Array<T>` has no
  capacity constructor (`Array<T>.withCapacity` fails to link), so Seen arrays
  grow by `push`.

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
| Small object | `class` instance + `obj.free()` | `Box<T>` | `std::unique_ptr<T>` (new/delete) | `allocator.create/destroy`, `std.heap.c_allocator` |
| Array of records | `Array<Rec>` (pointers to heap objects) | `Vec<Rec>` | `std::vector<Rec>` | `std.ArrayList(Rec)` |
| Hash map | built-in `HashMap<Int, V>` | `std::collections::HashMap` (SipHash) | `std::unordered_map` | `std.AutoHashMap` (`footprint`), `std.array_hash_map.Auto` (`steady_state`) |
| Strings | `String`, `"item-" + i.toString()` | `String`, `format!` | `std::string`, `std::to_string` | `[]u8`, `bufPrint` + `allocator.dupe` |
| Arena | runtime `seen_arena_*` API, 8 MiB | `bumpalo::Bump::with_capacity(8 MiB)` | `std::pmr::monotonic_buffer_resource` over an 8 MiB buffer | `std.heap.ArenaAllocator` over `c_allocator`, `reset(.retain_capacity)` |

## Allocators

Rust (`System`), C++ (`operator new`) and Zig (`std.heap.c_allocator`) all
call glibc `malloc`/`free`. Differences between those three come from their
data structures, not from the allocator.

Seen is different for small objects. The Seen runtime
(`seen_runtime/seen_runtime.c`) serves class instances and short strings of up
to 80 bytes from its own size-class pool allocator: ten classes (8 to 80
bytes), 1 MiB slabs obtained from glibc `malloc`, per-class free lists, no
per-object header. Consequences visible in the results:

* Lower per-object overhead: a 32-byte node costs 32 bytes in Seen and 48 bytes
  with glibc (`rss_return` peak: about 159 MB vs. 221 MB).
* Freed slots are recycled but slabs are never released, so pool memory is
  never returned to the OS (`rss_return`: about 125 MB retained).
* `seen_pool_free` finds the owning slab by walking the slab list, so the cost
  of one free grows with the number of slabs. Freeing 10,000,000 records
  (about 240 slabs) takes about 4.5 s, roughly 450 ns per free; this is why
  the Seen `footprint` and `rss_return` runs are slow.

Larger Seen allocations (array storage, hash-map tables, arenas) come from
glibc `malloc`.

## Seen-specific notes (compiler 0.23.0-dev)

* **No contiguous array of structs.** `Array<Class>` and `Array<data struct>`
  both store 8-byte pointers to individually allocated objects, so the
  `footprint` structs phase costs 32 bytes per record instead of 24, and the
  objects must be freed one by one.
* **No automatic release.** Nothing is freed at scope exit; the programs call
  `obj.free()` and `array.free()` explicitly.
* **`String` has no destructor.** `s.free()` on a `String` compiles and does
  nothing. `footprint.seen` therefore calls the runtime function
  `seen_string_release_owned` (the entry point the standard library's
  `json.builder` uses) for the `toString()` temporary and for every element.
  Without those calls every string leaks.
* **`HashMap` storage cannot be released.** `map.free()` frees only the
  48-byte header; the runtime has no destructor for the key/value/state
  arrays (`rss_after_hashmap_free_kb` equals `rss_hashmap_kb`).
* **`HashMap` grows without bound under insert/remove churn.** Removals leave
  tombstones, and the table doubles whenever live entries plus tombstones reach
  70% of capacity, even when almost all of them are tombstones. In
  `steady_state` (100,000 live entries) Seen's RSS grows from 10 MB to 152 MB
  over 10,000,000 inserts, with a 217 MB transient peak, while the other three
  stay flat at 10-12 MB.
* **`region` / `arena` blocks do not compile.** `region bump { ... }` fails at
  link time (`undefined symbol: bump`), also for
  `tests/test_region_lifetime_ok.seen`. `arena.seen` uses the runtime arena
  API instead.
* **`ptr_deref_f64` is mistyped.** Using its result as a `Float` produces
  invalid LLVM IR. `arena.seen` reads the field with
  `transmute<Float>(ptr_deref_i64(p))`.
* RSS is read through libc `open`/`read`/`close` declared with `extern fun`
  (`__ReadFile` cannot read `/proc` files because they report size 0).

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
* **Arena capacity.** Seen's arena has a fixed capacity, so Rust and C++ are
  given the same 8 MiB up front. Zig's arena sizes itself during the first
  round and keeps that buffer.
* **Short runs.** `footprint` and `rss_return` finish in 0.1-0.2 s in Rust,
  C++ and Zig. They are memory measurements; their wall times are not
  meaningful throughput numbers except for showing the cost of Seen's pool
  free.
* `statm` RSS and the kernel's peak RSS (`ru_maxrss`) are accounted slightly
  differently, so an in-program sample can exceed the externally reported
  peak by a few hundred kB.

## Building

All commands run from the repository root; build output stays under
`.seen/agent-tools/bench-mem/`.

```bash
OUT=.seen/agent-tools/bench-mem
NAME=alloc_churn        # or footprint, rss_return, arena, steady_state

# Seen (add --bounds-check for the checked build)
scripts/run_with_project_artifacts.sh bench-mem-compile -- \
  scripts/run_in_hard_memory_scope.sh --label "bench mem compile" --timeout-secs 300 -- \
  $SEEN compile benchmarks/memory/$NAME/$NAME.seen $OUT/${NAME}_seen --no-cache

# Rust (all five binaries; bumpalo is the only dependency)
RUSTFLAGS="-C target-cpu=native" CARGO_TARGET_DIR=$PWD/$OUT/cargo-target \
  cargo build --release --manifest-path benchmarks/memory/Cargo.toml

# C++
g++ -O3 -march=native -flto -std=c++17 benchmarks/memory/$NAME/$NAME.cpp -o $OUT/${NAME}_cpp

# Zig 0.17 (links libc)
zig build-exe -OReleaseFast -lc -femit-bin=$OUT/${NAME}_zig \
  --cache-dir $OUT/zig-cache --global-cache-dir $OUT/zig-gcache \
  benchmarks/memory/$NAME/$NAME.zig
```

Verified with Seen 0.23.0-dev, rustc 1.93.0, GCC 16.2.1, Zig 0.17.0 and glibc
2.44 on Linux x86-64. The Seen programs produce the same checksums with and
without `--bounds-check`.
