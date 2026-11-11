# Safety link ABI: links and region routing (work item R1)

Status: ABI published at tag `safety-link-abi`. Header: `seen_runtime/seen_link.h`.
Implementation: `seen_runtime/seen_link.c` (compiled as part of `seen_runtime.c`).
Specification: `docs/design/memory-safety-model.md` sections 3.6, 3.7, 7.
`SEEN_LINK_ABI_VERSION` is 1.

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

Objects are 16-byte aligned. Storage is type-stable: a slot never moves, never
changes size class and its memory is never returned to the OS, so loading the
generation through any link that was ever valid is a defined read.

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

Cost of the mitigation: retired slots are permanent. The loss is one slot per
65534 drops of that slot, i.e. `slot_bytes / 65534` bytes per link allocation
in the worst case (every allocation reuses a slot). For a 64-byte object
(80-byte slot) that is 0.0012 bytes per allocation: 10 million link
allocate/drop pairs per second leak about 12 KiB/s, about 1 GiB per day. A
workload at 100 thousand pairs per second loses about 10 MiB per day. This is
real and unbounded for a process that churns links forever at a high rate. Not
implemented, possible later without an ABI change: when every slot of a slab
is retired, return its pages with `madvise(MADV_DONTNEED)`; the header then
reads 0, which is never a live generation, so checks stay correct and the cost
becomes address space only (128 TiB of user space lasts centuries at the rate
above). `seen_link_retired_count()` exposes the count so a long-running
program can watch it.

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
```

Do not add `readonly`, `noalias` or `nonnull` beyond what is written here
without checking the C side: `seen_link_alloc` may be declared
`noalias nonnull` (it never returns NULL and never returns a live object
twice); the check, pin and release functions read and write the header and
may panic.

| Function | Use | Behaviour | Cost |
|---|---|---|---|
| `seen_link_alloc(size)` | constructor of a `@linkable` class, instead of `seen_pool_alloc`/`seen_checked_malloc` | Returns a 16-aligned object with header set (live generation, no pins, no owner). **Not zero-filled**; zero it as after `seen_pool_alloc`. Never NULL. Never region-routed. | thread-local free-list pop; no lock |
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
string buffers. What is not: `seen_link_alloc` (rule R1), the fallible
`seen_try_*` primitives when called directly, runtime-internal state, and the
runtime-native containers that allocate through `seen_try_malloc` (`Vec`,
`BTreeMap`, `ByteArray`, maps): those stay on the heap and must still be
dropped individually or they leak.

Release: every runtime release path (`seen_pool_free`, `seen_arr_free`,
`seen_arr_release`, string release, `seen_checked_free`, and every internal
`free`) tests ownership first when the thread has a live region and does
nothing for a region-owned pointer. The compiler must stop emitting libc
`free` directly for values that can be region-bound (four `call void @free(`
sites exist in `compiler_seen/src` today); use `seen_checked_free`.

Allocation follows the owner:

- growing a region-owned buffer allocates in that buffer's region, also inside
  `outside { }` or a nested region;
- growing a heap-owned buffer stays on the heap while a region is routing;
- the first buffer of an empty array goes where the array header lives.

Routed blocks carry a 16-byte prefix (size and accounting), so the region can
grow the most recent block in place and keep `memoryStats()` exact.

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

`tests/compiler_regressions/seen_link_bench.c`, clang -O3, x86-64, best of 7
rounds (run by `tests/misc_root_tests/seen_link_runtime_abi.sh`, not gated):

| Operation | ns/op |
|---|---|
| field read through a raw pointer | 1.37 |
| field read through a link, inline check | 1.34 |
| field read through a link, `seen_link_check()` call | 1.46 |
| `seen_link_is_alive()` | 1.58 |
| pin shared + release | 2.43 |
| pin exclusive + release | 2.19 |
| `seen_link_alloc(48)` + `seen_link_free` | 5.80 |
| `seen_pool_alloc(48)` + `seen_pool_free`, before this work | 6.52 |
| `seen_pool_alloc(48)` + `seen_pool_free`, now | 6.78 |
| `seen_checked_malloc(256)` + free, before / now | 15.9 / 15.8 |
| `seen_pool_alloc(48)` inside a routed region (65536 objects, incl. exit) | 3.7 |
| region enter + exit, empty | 22 |
| heap pool alloc + free while a region is live | 8.7 |

The inline check is within noise of the unchecked read in this loop (the
header shares a cache line with the object). The routing test adds about
0.25 ns (4%) to a pool allocate/free pair outside any region; `malloc`-backed
allocation is unchanged.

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
