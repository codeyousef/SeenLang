# Safety link ABI: links and region routing (work item R1)

Status: ABI published at tag `safety-link-abi`. Header: `seen_runtime/seen_link.h`.
Implementation: `seen_runtime/seen_link.c` (compiled as part of `seen_runtime.c`).
Specification: `docs/design/memory-safety-model.md` sections 3.6, 3.7, 7.
`SEEN_LINK_ABI_VERSION` is 2.

### Changes from version 1 (tag `safety-link-abi`)

For the compiler side (branch safety/links). Nothing else changed: the link
encoding, the header offsets, the inline check, `link(x)` and A4 sequences,
every other signature and the panic texts are as in version 1.

1. `seen_link_alloc` returns **8-byte** aligned objects (was 16), the same
   guarantee `seen_pool_alloc` gives class instances today.
   `SEEN_LINK_OBJECT_ALIGNMENT` is 8; `SEEN_LINK_OBJECT_ALIGNMENT_MAX` is 16.
   The header stays 8-byte aligned, so `load i16 ..., align 8` is still valid.
2. New: `declare ptr @seen_link_alloc_aligned(i64, i64) nounwind` for a
   `@linkable` class that needs 16-byte alignment (SIMD or 128-bit fields).
   Alignment <= 8 behaves like `seen_link_alloc`; 16 gives 16; anything else
   aborts.
3. New: `declare i64 @seen_link_reclaimed_bytes() nounwind` (introspection).
4. The 8 bytes before the header no longer belong to the allocator: the slot
   is exactly header + object. Compiled code never read them.
5. A header in a reclaimed page reads generation 0 (never live), see 1.1.

Reason: with a 16-byte prefix a 16-byte node took a 32-byte slot, and a
shuffled walk over 1M nodes was 1.5x slower than the same walk over a
contiguous array (measurements in section 3). The slot is now 24 bytes.

All integers are `i64`, all pointers are `ptr`, every function is `nounwind`.
The `declare` lines below match the C signatures exactly; emit them verbatim
(deduplicated, like every other runtime declaration).

## 1. Link encoding

A `Link<T>` is one `i64`:

```
link    = (generation << 48) | address        ; generation: 16 bits, address: 48 bits
address = link & 0x0000FFFFFFFFFFFF = and i64 %link, 281474976710655
null    = 0
```

`address` is the object pointer (first field), not the header.

Object header, 8 bytes immediately before the object:

| Offset from object | Type | Field | Meaning |
|---|---|---|---|
| -8 | `i16` | generation | compared with `link >> 48` |
| -6 | `i16` | pins | bit 15 exclusive, bits 0..14 shared count, `0xFFFF` free slot |
| -4 | `i32` | owner_index | `Pool<T>` slot, `0xFFFFFFFF` none |

The header is the whole per-object overhead: the slot is header + object,
the payload is rounded up to a multiple of 8, and objects are 8-byte aligned
(`seen_link_alloc_aligned(size, alignment)` accepts powers of two through
256; the compiler derives the actual target LLVM alignment). Storage is type-stable: a slot
never moves or changes size class, and its address range is never unmapped,
so loading the generation through any link that was ever valid is a defined
read. Segments are 256 KiB, aligned to their size (the allocator finds a
slot's segment by masking the address), and come from 2 MiB-aligned arenas so
that the kernel can back them with transparent huge pages.

### The 16-bit generation: wraparound risk and mitigation

Without mitigation a 16-bit generation is unsound, not merely unlikely to
fail: the free list is LIFO, so one slot can be dropped and reallocated 65536
times in a few milliseconds, after which a stale link compares equal again.

Mitigation implemented: generations run 1..0xFFFE. Each drop adds one. When
the generation reaches 0xFFFF the slot is **retired**: it is never put back on
a free list, and 0xFFFF is never placed in a link. A slot therefore serves at
most 65534 objects and no generation is ever reused, so a stale link can never
match. Detection is deterministic, not probabilistic. Generation 0 is never
live either, so a zero-filled page reads as "no object".

A link can never carry generation 0 or 0xFFFF, because `seen_link_make` copies
a live header generation. The check therefore needs only its one compare,
including against reclaimed pages, which read 0.

### 1.1 Reclaiming retired slots

Retirement alone leaks one slot per 65534 drops of that slot: about 1 GiB a
day at 10 million link allocate/drop pairs per second. Retired memory is now
returned to the OS, without widening the generation and without scanning for
links.

Scheme. Each segment counts, per reclaim unit (4 KiB, or the OS page size if
larger), the slots overlapping that unit that are not retired. A slot is
counted out of every unit it overlaps when it retires. When a unit's count
reaches 0, every slot touching it is retired, so no live object, free-list
link or future allocation can be there. The unit is then reset to fresh zero
pages: `madvise(MADV_DONTNEED)` on Linux, a fixed anonymous remap on macOS,
decommit plus recommit on Windows. Its bytes go back to the Seen memory
budget. Unit 0 of a segment holds the segment header and is never reset. A
dedicated (single-object) segment returns everything but its first unit when
its slot retires.

Why it is sound. The allocator never writes to a reset unit again and never
hands out an address in it again. Stale links into it read generation 0,
which no link carries, so they stay dead forever. Reads stay defined because
the range stays mapped. No epoch or sweep is needed: the proof that no link
can match is that the address is never reissued.

Bounds.
- Memory that is retired but not yet returned lies only in units that still
  overlap a non-retired slot (live, free, or not yet carved). That is at most
  two units per such slot, so it is bounded by the peak object population,
  not by how long the program runs or how much it churns.
- Address space is consumed only by fully retired units: `stride / 65534`
  bytes per allocation. For a 24-byte slot at 10 million allocations per
  second that is about 3.7 KB/s, so 128 TiB of user address space lasts more
  than 1000 years.

`seen_link_retired_count()` and `seen_link_reclaimed_bytes()` expose both.

### Address width and the fat fallback

48 address bits are enough on x86-64 Linux and Windows and arm64 macOS with
default mappings. The link allocator checks every slab it obtains and aborts
with `link allocator: address does not fit in 48 bits; rebuild with
SEEN_LINK_FAT` rather than create a link that would lose address bits.
`SEEN_LINK_FAT` is the reserved compile-time fallback (128-bit link: `i64`
address, `i64` generation, 16-byte header). It is not implemented: defining it
is a compile error. `seen_link_abi_encoding()` returns 1 (packed 48) so a
future fat-link compiler can refuse a packed runtime.

## 2. Link functions

```llvm
declare ptr  @seen_link_alloc(i64) nounwind
declare void @seen_link_free(ptr) nounwind
declare i64  @seen_link_make(ptr) nounwind
declare ptr  @seen_link_check(i64) nounwind
declare i64  @seen_link_is_alive(i64) nounwind
declare ptr  @seen_link_get(i64) nounwind
declare ptr  @seen_link_pin_shared(i64) nounwind
declare ptr  @seen_link_pin_exclusive(i64) nounwind
declare void @seen_link_object_pin_shared(ptr) nounwind
declare void @seen_link_object_pin_exclusive(ptr) nounwind
declare void @seen_link_release_shared(ptr) nounwind
declare void @seen_link_release_exclusive(ptr) nounwind
declare i64  @seen_link_owner_index(ptr) nounwind
declare void @seen_link_set_owner_index(ptr, i64) nounwind
declare void @seen_link_panic_stale(i64) nounwind noreturn cold
declare void @seen_link_panic_borrowed(ptr, i64) nounwind noreturn cold
declare void @seen_borrow_panic_overlap(i64, i64) nounwind noreturn cold
declare void @seen_borrow_check_disjoint(i64, i64) nounwind
declare i64  @seen_link_abi_version() nounwind
declare i64  @seen_link_abi_encoding() nounwind
declare i64  @seen_link_live_count() nounwind
declare i64  @seen_link_retired_count() nounwind
declare i64  @seen_link_reserved_bytes() nounwind
declare i64  @seen_link_reclaimed_bytes() nounwind
declare ptr  @seen_link_alloc_aligned(i64, i64) nounwind
```

Do not add `readonly`, `noalias` or `nonnull` beyond what is written here
without checking the C side: `seen_link_alloc` may be declared
`noalias nonnull` (it never returns NULL and never returns a live object
twice); the check, pin and release functions read and write the header and
may panic.

| Function | Use | Behaviour | Cost |
|---|---|---|---|
| `seen_link_alloc(size)` | constructor of a `@linkable` class, instead of `seen_pool_alloc`/`seen_checked_malloc` | Returns an 8-aligned object with header set (live generation, no pins, no owner). **Not zero-filled**; zero it as after `seen_pool_alloc`. Never NULL. Never region-routed. | thread-local free-list pop; no lock |
| `seen_link_alloc_aligned(size, align)` | constructor of a `@linkable` class whose fields need target-specific alignment | As `seen_link_alloc`, aligned to `align` for powers of two through 256; both the first object and the selected stride are multiples of `align`. | same |
| `seen_link_free(obj)` | drop glue of a `@linkable` class, after field drops | Panics `link.borrowed` if pinned. Generation += 1; retires the slot at 0xFFFF. Aborts on double free or a non-link pointer. NULL is a no-op. | two header stores, one push |
| `seen_link_make(obj)` | `link(x)` | `(generation << 48) \| obj`. Inline it. NULL gives 0. | one 16-bit load |
| `seen_link_check(link)` | out-of-line instant check | Object, or panic `link.stale` (also for 0). | see inline form |
| `seen_link_is_alive(link)` | `l.isAlive()` | 0/1, never panics; 0 for the null link. | one load, one compare |
| `seen_link_get(link)` | `if let n = l.get()` | Object or NULL, never panics. | one load, one compare |
| `seen_link_pin_shared(link)` | shared borrow through a link that spans a call | Check, then shared count += 1. Panics `link.stale`, or `link.borrowed` if exclusively held or the count is 32767. | check + load, compare, store |
| `seen_link_pin_exclusive(link)` | exclusive borrow through a link | Check, then set bit 15. Panics `link.borrowed` if any pin is held. | same |
| `seen_link_object_pin_shared(obj)` / `_exclusive(obj)` | rule L4: borrow through the owner path spanning a call | Same header update, no generation check. | load, compare, store |
| `seen_link_release_shared(obj)` / `_exclusive(obj)` | every exit edge of the borrow | Undo the pin. Unbalanced release aborts. | load, store |
| `seen_link_owner_index(obj)` / `seen_link_set_owner_index(obj, i)` | `Pool<T>` | 32-bit index, -1 for none. | one load / store |
| `seen_borrow_check_disjoint(i, j)` | rule A4 with non-constant indices | Panics `borrow.overlap` if `i == j`. Inline it. | one compare |

### Inline sequences the compiler should emit

Instant check (field read or write of a `Copy` field through a link known to
be non-null; for `Link<T>?` branch on `icmp eq i64 %link, 0` first):

```llvm
  %addr = and i64 %link, 281474976710655
  %gen64 = lshr i64 %link, 48
  %gen = trunc i64 %gen64 to i16
  %obj = inttoptr i64 %addr to ptr
  %hdr = getelementptr inbounds i8, ptr %obj, i64 -8
  %cur = load i16, ptr %hdr, align 8
  %ok = icmp eq i16 %cur, %gen
  br i1 %ok, label %live, label %stale, !prof !{!"branch_weights", i32 1048575, i32 1}
stale:
  call void @seen_link_panic_stale(i64 %link)
  unreachable
live:
```

Do not mark the generation load `!invariant.load`: it changes on drop. Two
checks of the same link with no intervening call or store through an
unrelated pointer fold under GVN without help.

`link(x)`:

```llvm
  %hdr = getelementptr inbounds i8, ptr %obj, i64 -8
  %g = load i16, ptr %hdr, align 8
  %g64 = zext i16 %g to i64
  %hi = shl i64 %g64, 48
  %p = ptrtoint ptr %obj to i64
  %link = or i64 %hi, %p
```

A4 disjointness:

```llvm
  %same = icmp eq i64 %i, %j
  br i1 %same, label %overlap, label %ok
overlap:
  call void @seen_borrow_panic_overlap(i64 %i, i64 %j)
  unreachable
```

### Panics

One line on stderr, then `abort()`:

```
PANIC: link.stale: link used after its object was dropped (object 0x..., link generation 7, slot generation 8)
PANIC: link.stale: null link dereferenced
PANIC: link.borrowed: cannot take an exclusive borrow: the object is already borrowed (object 0x..., 2 shared borrows)
PANIC: link.borrowed: cannot drop: the object is still borrowed (object 0x..., exclusive borrow)
PANIC: borrow.overlap: two exclusive element borrows name the same element (index 3 and index 3)
```

### Threading

Links and linkable objects are thread-confined (`E_LINK_SEND`). The link
allocator keeps free lists per thread and takes no lock; header updates are
plain loads and stores. When a thread exits its free slots are parked and
adopted by the next thread that needs a link heap (POSIX; on Windows they
stay parked).

## 3. Region routing

```llvm
declare ptr  @seen_region_scope_enter(i64, i64) nounwind
declare void @seen_region_scope_exit(ptr) nounwind
declare i64  @seen_region_outside_begin() nounwind
declare void @seen_region_outside_end(i64) nounwind
declare i64  @seen_region_scope_mark() nounwind
declare i64  @seen_region_route_target() nounwind
declare void @seen_region_scope_unwind(i64, i64) nounwind
declare ptr  @seen_region_scope_alloc(ptr, i64, i64) nounwind
declare i64  @seen_region_owns(ptr) nounwind
declare i64  @seen_region_scope_depth() nounwind
declare i64  @seen_region_scope_used(ptr) nounwind
declare i64  @seen_region_scope_reserved(ptr) nounwind
declare void @seen_checked_free(ptr, i64) nounwind
```

| Function | Use | Behaviour | Cost |
|---|---|---|---|
| `seen_region_scope_enter(initial_bytes, strategy)` | entry of a strict `region { }` | New routed region, becomes the routing target. `initial_bytes <= 0` means 64 KiB. Grows by chunks; never NULL. | one heap allocation |
| `seen_region_scope_exit(region)` | every exit edge of the block | Releases everything allocated in the region; restores the previous target. Must be the innermost live region of this thread, else abort. | one heap free per chunk |
| `seen_region_outside_begin()` | `outside { }`, `promote(v)` | Target becomes the allocator enclosing the current target (outer region or heap). Returns a token. Nests. | two thread-local accesses |
| `seen_region_outside_end(token)` | exit edges of `outside { }` | Restores the saved target. | one store |
| `seen_region_scope_mark()` + `seen_region_route_target()` / `seen_region_scope_unwind(mark, target)` | `try`/`catch` landing sites | Exits every region entered after the mark, innermost first; restores the target. | as exit |
| `seen_region_scope_alloc(region, size, align)` | direct allocation when the region is statically known | Bump allocation, not zero-filled. | add, compare |
| `seen_region_owns(p)` | tests, diagnostics | 0/1 for the calling thread's live regions. | thread-local load when no region is live |
| `seen_checked_free(p, size)` | compiler-emitted frees | No-op for region-owned `p`; otherwise frees and returns `size` to the budget. | thread-local load + `free` |

What is routed while a region is the target: `seen_pool_alloc`,
`seen_checked_malloc`, `seen_checked_realloc`, `seen_checked_aligned_alloc`,
array headers and buffers (`seen_arr_new_*`, pushes and other growth), runtime
string buffers, and the runtime-native containers (below). What is not:
`seen_link_alloc` (rule R1), the fallible `seen_try_*` primitives when called
directly, and runtime-internal state.

### Runtime containers

The runtime-native containers are routed too: `Vec` (Int, String, Float),
`HashMap` (all four key/value layouts), `BTreeMap` (all four), `LinkedList`
(Int, String), `Map`, `SmallVec`, `ByteArray`, the runtime `ByteBuffer`, and
the `Int32/Int64/Float32/Float64` buffers. The stdlib wrappers built on them
(`HashSet`, `Set`, `BTreeSet`, `StringHashMap`, `StringBuffer`, `ByteBuffer`)
hold only these containers, arrays and class instances, so they are routed
as well. The region checker can therefore drop these types from
`E_REGION_DROP_TYPE`.

- A container header is a value: it comes from the current routing target.
- Everything the container owns (buffers, entry arrays, list nodes, `Map` key
  copies) is allocated where its header lives. A region container stays in
  its region, also when grown inside `outside { }`. A heap container stays on
  the heap when it grows while a region is routing, so it survives the
  region.
- `Option` boxes and result arrays returned by lookups (`get`, `keys`,
  `values`) are values handed to the caller and come from the current target.
- Releasing a region container, or anything it owns, is a no-op.

New destroy functions (there were none for these four families, plus `Map`
and `SmallVec`). Each frees storage and header and returns the bytes to the
budget; each is a no-op for a container in a routed region:

```llvm
declare void @Vec_free(ptr) nounwind
declare void @Vec_free_str(ptr) nounwind
declare void @Vec_free_float(ptr) nounwind
declare void @HashMap_free(ptr) nounwind
declare void @HashMap_free_str(ptr) nounwind
declare void @HashMap_free_str_str(ptr) nounwind
declare void @HashMap_free_int_str(ptr) nounwind
declare void @BTreeMap_free(ptr) nounwind
declare void @BTreeMap_free_str(ptr) nounwind
declare void @BTreeMap_free_str_str(ptr) nounwind
declare void @BTreeMap_free_int_str(ptr) nounwind
declare void @LinkedList_free(ptr) nounwind
declare void @LinkedList_free_str(ptr) nounwind
declare void @Map_free(ptr) nounwind
declare void @seen_small_vec_free(i64) nounwind
```

Native containers keep independent String counts, copying a borrowed view
when necessary. Generated owning-element callbacks release other owned keys
and values. Logical element cleanup still runs for regional containers: an
element can own a String count or resource outside the region. `ByteArray`
and primitive buffers retain their storage-only release contract.

Physical release (`seen_pool_free`, `seen_arr_free`, `seen_arr_release`,
`seen_checked_free`, and internal buffer frees) recognizes regional storage
and leaves it for bulk reclamation. Generated code must use these ownership-aware
release helpers rather than libc `free` for storage that can be regional.

Ordinary generated owning glue uses this additional runtime ABI:

```llvm
declare i1 @seen_region_defer_drop(ptr, ptr) nounwind
```

The first argument is the allocation address, and the second is a
`void (i64)` callback receiving that same address as a word. A false return
means heap storage: the caller runs its cleanup body immediately. A true
return means regional storage: the owning region queues the callback once
per allocation, including across repeated calls and nested regions. The
region drains callbacks before reclaiming any chunks. Child owning drops
enter the same guard, making cyclic cleanup iterative and releasing heap
children normally. Completed callbacks remain in the region's deduplication
index until bulk reclamation, so a back edge cannot schedule an object again.

Immutable RC objects register their member cleanup through
`seen_value_region_cleanup` using the same queue and deduplication index.
Partial construction registers allocation-only rollback separately; it must
never register a full-object destructor for uninitialized fields. These
runtime cleanup rules do not change the checker's restrictions on creating
user-destructor or foreign-resource types directly in a region.

Allocation follows the owner:

- growing a region-owned buffer allocates in that buffer's region, also inside
  `outside { }` or a nested region;
- growing a heap-owned buffer stays on the heap while a region is routing;
- the first buffer of an empty array goes where the array header lives.

Routed blocks carry no header: a 32-byte object costs 32 bytes, aligned to 8
for `seen_pool_alloc` sizes and to 16 or more otherwise. A tree of 1M 32-byte
nodes grows resident memory by 33.6 MB in a region, against 33.9 MB on the
heap; with the old 16-byte prefix it was 50.4-51.4 MB. Building it costs
7.0 ns/node against 13-14.5 on the heap.

Accounting is per chunk. A chunk is charged to the Seen memory budget when
the region obtains it and credited when the region ends. Every budgeted
release helper (`seen_pool_free`, `seen_checked_free`,
`seen_aligned_buffer_free` and the internal free-and-release helpers used by
arrays, strings and containers) recognises a region-owned pointer before it
touches the budget and does nothing. So a released block keeps its chunk's
charge until the region really returns the memory, and `memoryStats()` stays
exact.

Because chunks double, the budget can be charged up to about 2x the bytes a
region has touched; the untouched tail of the newest chunk is charged but not
resident (67 MB charged for the 33.6 MB tree above). The newest block still
grows in place, because it ends at the chunk cursor.

Threading: routing state is a per-thread stack. A region is entered, used and
exited by one thread. A new thread starts unrouted. Other threads may read
region memory while the region is alive but must not allocate, grow or free
through it.

Legacy `region { }` (`__seen_region_create`/`push`/`pop`/`destroy`) is
unchanged and routes nothing; strict modules call
`seen_region_scope_enter`/`exit` instead.

A thread keeps up to 16 MiB of released overflow chunks for its next region
(not charged to the memory budget, freed at thread exit), so a region that
outgrows its first chunk does not pay page faults again each time.

### Measured cost

AMD Ryzen 9 7950X3D, clang -O3, best of 7 rounds, pinned to one core
(`taskset -c 2`, the 96 MB V-cache die, unless noted). "Before" is version 1
(commit e5614b11). Both benchmarks run in
`tests/misc_root_tests/seen_link_runtime_abi.sh` and are not gated.

Pointer chase (`tests/compiler_regressions/seen_link_chase_bench.c`): a
linked list of 16-byte nodes `{value, next}`, ns per hop. "Array + index" is
the Rust equivalent (`Vec<Node>` plus `usize` with a bounds check); "pool
pointer" is an unchecked pointer to a `seen_pool_alloc(16)` object; "link" is
a checked link with the inline check.

| Walk | Array + index | Pool pointer | Link before (32 B slot) | Link now (24 B slot) |
|---|---|---|---|---|
| 1M nodes, allocation order | 1.45 | 1.08 | 1.42 | 1.49 |
| 1M nodes, shuffled | 12.9 | 15.9 | 19.2 | 13.2 |
| 1M nodes, shuffled, 32 MB L3 die (cpu 14) | 12.0 | 15.5 | 46-55 | 12.4-13.6 |
| 8M nodes, shuffled (DRAM) | 43 | 51 | 92 | 69 |
| 8M nodes, shuffled (DRAM), cpu 14 | 100 | 110 | 117 | 103 |

Links now match the array within noise while the list fits in cache, and beat
the pool pointer. The pool pointer is slower than the array because its
malloc'd slabs never get huge pages, so a random walk misses the TLB; link
arenas do get them. At 8M nodes on the V-cache die links stay 1.6x the array.
The cause is footprint: 192 MB of slots against 128 MB of array, and the
96 MB cache holds more of the array. Rust's `Rc<RefCell<Node>>` (at least 40
bytes per node) has a larger footprint than either.

Run-to-run variance (15 runs each, shuffled 1M nodes, median / min-max,
ns/hop). The benchmark also reports, per run, how much of the walked memory
sits on transparent huge pages. "24-byte pointer" is an unchecked walk over
24-byte pool nodes: the link footprint without the check.

| Placement | Array + index | Pool pointer | 24-byte pointer | Link | Link memory on huge pages |
|---|---|---|---|---|---|
| cpu 2 (96 MB L3) | 12.9 / 12.9-12.9 | 15.9 / 15.9-16.0 | 17.7 / 17.7-17.8 | 13.2 / 13.2-13.3 | all touched memory, every run |
| cpu 14 (32 MB L3, shared) | 12.2 / 12.1-13.5 | 17.0 / 15.8-21.1 | 49.7 / 38-65 | 31.4 / 13.1-61.9 | same |
| unpinned | 12.4 / 12.1-17.4 | 17.1 / 15.9-45.7 | 46.3 / 36-84 | 39.6 / 13.9-64.7 | same |
| cpu 14, 512K nodes (12 MB) | 11.7 / 11.7-11.8 | 13.0 / 12.9-13.1 | 13.7 / 13.6-16.7 | 12.0 / 12.0-12.5 | same |
| cpu 2, huge pages denied | 16.2 / 16.2-16.3 | 16.0 / 15.9-16.0 | 17.7 / 17.7-17.8 | 18.2 / 18.2-18.3 | none |

The swing reported from compiled Seen (median 32 against 21 for plain
references) is the L3 capacity cliff on the 32 MB die, not huge pages.
- Huge pages back all touched link memory in every run.
- The unchecked walk with the same 24-byte footprint swings even more.
- Halving the list removes the swing on the same core.
- With huge pages denied the walk is slower (18.2) but steady.

24 MB of link slots sits close to a 32 MB L3 that other processes on the die
compete for; 16 MB of array or 16-byte pool nodes does not. 24 bytes is the
floor for a 16-byte payload with an 8-byte header, and Rust's generational
equivalent (`slotmap`, a 4-byte version next to each value) also uses
24-byte slots for a 16-byte value. Compare link benchmarks pinned to one
core, or against the 24-byte pointer control.

Operations (`tests/compiler_regressions/seen_link_bench.c`, ns/op, unpinned
run inside the capped regression script):

| Operation | ns/op |
|---|---|
| field read through a raw pointer | 1.30 |
| field read through a link, inline check | 1.44 |
| field read through a link, `seen_link_check()` call | 1.29 |
| `seen_link_is_alive()` | 1.47 |
| pin shared + release | 2.18 |
| pin exclusive + release | 2.18 |
| `seen_link_alloc(48)` + `seen_link_free` | 5.32 |
| `seen_pool_alloc(48)` + `seen_pool_free` | 6.77 |
| `seen_checked_malloc(256)` + free | 16.0 |
| `seen_pool_alloc(48)` inside a routed region (65536 objects, incl. exit) | 3.6 |
| region enter + exit, empty | 22 |

Allocating 65536 link objects and then freeing them all, pinned: allocation
costs the same as version 1, about 1.6-2.0 ns. Free costs about 0.6 ns more
for 48-byte objects and about 1 ns more for 16-byte objects. The extra time
is the exact slot validation: the segment-header read plus a
multiply-and-compare that rejects any pointer inside a link segment that is
not a carved slot. Version 1 had only a per-slot magic word, which rejected
such pointers only probabilistically.

## 4. Changes to the existing region handle API (`seen_region.h`)

- `__seen_region_deref_handle` / `seen_region_deref_handle` now **panic**
  `region.stale` on a stale, foreign or malformed handle instead of returning
  NULL. `__seen_region_try_deref_handle` / `seen_region_try_deref_handle`
  return NULL/0 for callers that want to test.
- The packed `i64` handle no longer truncates: a handle slot is retired when
  its generation reaches 0xFFFF and region ids above 32 bits are refused, so a
  packed handle is lossless.
- A full handle table returns the invalid handle instead of stealing a live
  slot.
- The region stack is per thread; the region registry and handle table are
  guarded by a lock.

## 5. To be done on the compiler side (not part of R1)

- Delete the per-`borrow` call to `__seen_region_alloc_handle`
  (`ir_function_param_meta.seen:180-190`, `:326-329`).
- Add `seen_runtime/seen_link.c` and `seen_runtime/seen_link.h` to the runtime
  cache-key lists in `main_compiler.seen` (`programRuntimeInputIdentity` and
  the hash chain near line 723); until then a change to those two files alone
  does not invalidate a cached runtime object.

### Counted Copy storage and regions

Generated immutable reference-counted class values use `seen_value_alloc_owned`:
their allocation and owned String buffers have independent heap lifetimes.
Implicit copies can therefore leave a lexical region without changing object
identity or retaining an expired regional allocation. Region-owned unique
objects and collection storage continue to use the region allocator and escape
checks. Inline Copy Data has no allocation of its own; its reference-bearing
fields follow the same counted lifetime rule.

An owned String acquired from a view or an explicit regional C capability is
copied to a counted heap buffer. Both acquiring a copy and transferring an
existing temporary return the actual resulting String, so argument, field and
return sinks preserve a replacement buffer identity. Static strings remain
static. Native String collection slots retain/copy through that same rule.
The low-level `seen_value_alloc` routed C capability and its regional sentinel
protocol remain available internally; they do not confer escaping Copy storage
on generated class instances.

### Regional roots with outside inline fields

A regional owner can contain an outside heap child whose inline Data fields are
partially destroyed. The field address alone cannot identify the regional owner.
The compiler follows the validated owned field path from its tracked root slot,
using authoritative closed field layouts. At each class ancestor it preserves
the actual regional pointer; it never uses the current allocation target as
ownership evidence. The nearest real regional ancestor supplies the fallback
owner to `seen_region_inline_set_live_for_owner`. A field physically owned by a
region always uses that actual region in preference to the fallback.

The existing region-owned `(address, exact cleanup callback)` validity records
also hold these outside places and their actual containing allocation base. Lookup checks active region records only when
external records exist. Releasing an outside allocation invalidates records with that exact allocation
base before storage can be reused, including checked heap, pool,
aligned inline-storage, observed libc free and retained Link-slot releases.
A zero-sized field at the allocation end still belongs to that allocation;
no half-open range or guessed class-size calculation determines its owner. Consumed pool-observer
releases also end the logical allocation lifetime. Forgotten rows are recycled
within their owning region; repeated allocate/free cycles use metadata bounded
by the peak number of concurrently recorded places. The ordinary release path
has a zero-external-record guard. The exceptional release scans the existing
active region record buckets, so its cost is linear in those bucket capacities
and records; no new allocation-address map or per-object flags are introduced.

An unsafe libc `free` of a managed class still skips its destructor and is not
a supported managed owner teardown; its observed release nevertheless ends the
exact allocation's validity associations. This protocol does not infer an
allocation size from allocator padding or reinterpret zeroed Data bytes as an
absent value.
