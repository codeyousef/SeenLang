// Seen Link Runtime ABI - checked links, scoped link borrows, region routing
//
// This header is the C ABI contract between the Seen compiler and the runtime
// for two parts of the memory-safety model (docs/design/memory-safety-model.md
// sections 3.6, 3.7 and 7; work item R1):
//
//   1. Links. `Link<T>` is a copyable, storable 64-bit reference to an object
//      of a `@linkable` class. Linkable objects live in a type-stable link
//      allocator and carry an 8-byte header holding a generation. Using a link
//      costs one 16-bit load and one compare against that generation.
//
//   2. Region routing. Inside `region { }` the ordinary allocation entry
//      points (seen_pool_alloc, seen_checked_malloc, array creation and
//      growth, string buffers) are served from the innermost routed region of
//      the calling thread and are released in bulk when the region ends.
//      Releasing a region-owned pointer through any runtime release function
//      is a no-op.
//
// Every function here is `nounwind`. Integer parameters and results are
// int64_t and pointers are plain `ptr` so that the LLVM declarations in
// docs/design/safety-link-abi.md match these C signatures exactly.
//
// ABI tag: safety-link-abi. SEEN_LINK_ABI_VERSION changes whenever a
// signature, the link encoding, or the header layout changes.

#ifndef SEEN_LINK_H
#define SEEN_LINK_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SEEN_LINK_ABI_VERSION 2

// ============================================================================
// Link encoding (one i64, `Copy`)
// ============================================================================
//
//    63            48 47                                             0
//   +----------------+-----------------------------------------------+
//   |  generation    |             object address                    |
//   +----------------+-----------------------------------------------+
//
//   link    = (generation << 48) | address
//   address = link & SEEN_LINK_ADDRESS_MASK      (points at the object, i.e.
//                                                 at the first field, not at
//                                                 the header)
//   null    = 0   (`Link<T>?` uses 0; no live link is ever 0 because a live
//                  generation is never 0)
//
// The link allocator refuses (aborts with a clear message at slab creation)
// to hand out an address that does not fit in SEEN_LINK_ADDRESS_BITS, so the
// packing is lossless on every target where the runtime starts. The three
// release platforms (x86-64 Linux and Windows, arm64 macOS) give user space
// at most 47 or 48 address bits by default.
//
// Fat fallback hook. A target whose user addresses do not fit in 48 bits
// (x86-64 LA57 or arm64 LVA with opt-in high mappings, pointer-tagging
// allocators) must be built with SEEN_LINK_FAT. That selects a 128-bit link
// {address i64, generation i64} with a 64-bit generation in a 16-byte header.
// The fat encoding is reserved, not implemented: defining SEEN_LINK_FAT is a
// compile error today, and seen_link_abi_encoding() lets a compiler built for
// one encoding refuse a runtime built for the other at program start.

#define SEEN_LINK_ADDRESS_BITS      48
#define SEEN_LINK_ADDRESS_MASK      0x0000FFFFFFFFFFFFull
#define SEEN_LINK_GENERATION_SHIFT  48
#define SEEN_LINK_NULL              ((int64_t)0)

// Generation values. A slot starts at 1. Every drop adds one. A slot whose
// generation reaches SEEN_LINK_GENERATION_RETIRED is never handed out again,
// so a 16-bit generation can never wrap and a stale link can never match.
// 0 is never a live generation (reserved so that a zero-filled or reclaimed
// page reads as "no object here"). seen_link_make copies a live header
// generation, so no link ever carries 0 or 0xFFFF; the check therefore needs
// only the one equality compare.
#define SEEN_LINK_GENERATION_NONE    0x0000u
#define SEEN_LINK_GENERATION_FIRST   0x0001u
#define SEEN_LINK_GENERATION_LAST    0xFFFEu   // last generation that can be live
#define SEEN_LINK_GENERATION_RETIRED 0xFFFFu   // slot permanently out of service

#define SEEN_LINK_ENCODING_PACKED48  1   // this header
#define SEEN_LINK_ENCODING_FAT128    2   // reserved

#ifdef SEEN_LINK_FAT
#error "SEEN_LINK_FAT (128-bit links) is reserved but not implemented"
#endif

// ============================================================================
// Object header (8 bytes immediately before the object)
// ============================================================================
//
//   object - 8 : uint16_t generation     compared against the link
//   object - 6 : uint16_t pins           bit 15 = exclusive borrow,
//                                        bits 0..14 = shared borrow count,
//                                        0xFFFF = slot is free
//   object - 4 : uint32_t owner_index    slot index inside the owning
//                                        Pool<T>, or SEEN_LINK_NO_OWNER
//
// Fields are separate (not one packed integer) so the layout is the same on
// little- and big-endian targets. The header is the whole per-object
// overhead: slot = header + object, nothing before the header. Objects from
// seen_link_alloc are 8-byte aligned (the guarantee seen_pool_alloc gives
// class instances today); seen_link_alloc_aligned accepts power-of-two alignments through 256.
//
// The header is not atomic. Links and linkable objects are neither `Send`
// nor `Share` (design rule L5, E_LINK_SEND): every header read or write
// happens on the thread that owns the object.

typedef struct SeenLinkHeader {
    uint16_t generation;
    uint16_t pins;
    uint32_t owner_index;
} SeenLinkHeader;

#define SEEN_LINK_HEADER_BYTES        8
#define SEEN_LINK_HEADER_OFFSET       (-8)      // from the object pointer
#define SEEN_LINK_GENERATION_OFFSET   (-8)      // i16
#define SEEN_LINK_PINS_OFFSET         (-6)      // i16
#define SEEN_LINK_OWNER_INDEX_OFFSET  (-4)      // i32
#define SEEN_LINK_PIN_EXCLUSIVE       0x8000u
#define SEEN_LINK_PIN_SHARED_MAX      0x7FFFu   // 32767 simultaneous shared borrows
#define SEEN_LINK_PIN_FREE            0xFFFFu
#define SEEN_LINK_NO_OWNER            0xFFFFFFFFu
#define SEEN_LINK_OBJECT_ALIGNMENT    8         // seen_link_alloc
#define SEEN_LINK_OBJECT_ALIGNMENT_MAX 256       // seen_link_alloc_aligned

// ============================================================================
// Link allocation
// ============================================================================

// Allocate storage for one linkable object of `size` bytes and return the
// object pointer (8-byte aligned, header already initialised: live
// generation, pins 0, owner_index SEEN_LINK_NO_OWNER). Payload is rounded up
// to a multiple of 8, so a 16-byte object occupies a 24-byte slot.
//
// The bytes are NOT zero-filled: a recycled slot holds stale data. The
// compiler zero-fills exactly as it does after seen_pool_alloc.
//
// Storage is type-stable: a slot keeps its address, size class and header
// position for the life of the process and its address range is never
// unmapped, so reading the header through any link that was ever valid is
// always a defined read. Physical pages whose slots are all retired are
// returned to the OS and read back as zero (generation 0, never live).
//
// Never returns NULL: aborts through the runtime allocation-failure path when
// memory or the Seen memory budget is exhausted. Never served from a region
// (design rule R1: linkable objects are exempt from routing).
// Cost: pop of a thread-local free list (about the cost of seen_pool_alloc,
// without its global allocator guard).
void* seen_link_alloc(int64_t size);

// Same, for a type with target-specific alignment (SIMD or nested fields).
// Power-of-two alignments from 1 through 256 are supported. Values <= 8 use
// the ordinary allocator; wider types select a compatible size-class stride.
void* seen_link_alloc_aligned(int64_t size, int64_t alignment);

// Drop a linkable object: invalidate every link to it and recycle the slot.
// Panics `link.borrowed` if the object is pinned (shared or exclusive).
// Aborts on a pointer that is not a live link object (double free, foreign
// pointer). Adds one to the generation; if that reaches
// SEEN_LINK_GENERATION_RETIRED the slot is retired instead of recycled.
// `object` may be NULL (no-op).
// Cost: two header stores and a free-list push.
void seen_link_free(void* object);

// Cold allocation-provenance query, safe for arbitrary/null pointers. Returns
// 1 for storage inside any published Link segment, including dedicated,
// parked-thread, freed and retired slots. Does not dereference the pointer or
// assert that it names a live object. Ordinary heap pointers return 0.
int64_t seen_link_owns_storage(void* pointer);

// `link(x)`: build the link for a live object. The compiler normally inlines
// this (load i16 at object-8, shift, or). Aborts if `object` is not a live
// link object. `object == NULL` yields SEEN_LINK_NULL.
int64_t seen_link_make(void* object);

// ============================================================================
// Instant check (one field access through a link)
// ============================================================================

// Return the object for a live link; panic `link.stale` otherwise (including
// the null link). Out-of-line form of the sequence the compiler inlines:
//
//   addr = link & SEEN_LINK_ADDRESS_MASK
//   if (*(uint16_t*)(addr - 8) != (uint16_t)(link >> 48)) seen_link_panic_stale(link)
//
// The inline sequence does not need a separate null test only when the link
// is statically non-null; for `Link<T>?` the compiler tests for 0 first.
// Cost: mask, shift, one 16-bit load, one compare, one predictable branch.
void* seen_link_check(int64_t link);

// `l.isAlive()`: 1 if the link refers to a live object, else 0. Never panics.
// The null link is not alive.
int64_t seen_link_is_alive(int64_t link);

// `if let n = l.get()`: the object pointer if the link is alive, else NULL.
// Never panics. The result is only as durable as an unpinned access: pin it
// if it must survive a call.
void* seen_link_get(int64_t link);

// ============================================================================
// Scoped borrow through a link (pin / release)
// ============================================================================
//
// A borrow of the object, or of one of its owned fields, that lasts longer
// than one access (method call, argument, `let`/`ref` binding, iteration)
// pins the header for that extent and releases it on every exit edge.
// Shared pins nest (count); an exclusive pin excludes every other pin.

// Check the link and take a shared pin. Returns the object.
// Panics `link.stale` if the link is stale or null, `link.borrowed` if the
// object is exclusively borrowed or already has SEEN_LINK_PIN_SHARED_MAX
// shared borrows.
// Cost: the instant check plus one 16-bit load, compare and store.
void* seen_link_pin_shared(int64_t link);

// Check the link and take the exclusive pin. Returns the object.
// Panics `link.stale` if the link is stale or null, `link.borrowed` if the
// object has any pin.
void* seen_link_pin_exclusive(int64_t link);

// Pin through the owner path (design rule L4): a borrow of a linkable object
// taken from its owner, not from a link, sets the same header state when it
// spans a call. No generation check is needed (the owner is live). Panics
// `link.borrowed` on conflict exactly like the link forms.
void seen_link_object_pin_shared(void* object);
void seen_link_object_pin_exclusive(void* object);

// Release a pin taken by either pin form. Releasing a pin that is not held
// (underflow, or the wrong kind) aborts: it means the compiler emitted an
// unbalanced release.
// Cost: one 16-bit load and one store.
void seen_link_release_shared(void* object);
void seen_link_release_exclusive(void* object);

// ============================================================================
// Owner index (Pool<T>, design rule L6)
// ============================================================================

// The 32-bit index a Pool<T> stores in the header so remove(Link<T>) is O(1).
// seen_link_owner_index returns -1 when no owner index is set.
// seen_link_set_owner_index accepts 0..0xFFFFFFFE, or -1 to clear; any other
// value aborts.
int64_t seen_link_owner_index(void* object);
void seen_link_set_owner_index(void* object, int64_t index);

// ============================================================================
// Panics
// ============================================================================
//
// Each prints one line to stderr that starts with `PANIC: <code>: ` and then
// aborts (SIGABRT), like the other runtime panics. They never return.
//
//   link.stale     a link was used after its object was dropped, or a null
//                  link was dereferenced
//   link.borrowed  a pin, or a drop, conflicts with a pin that is still held
//   borrow.overlap two exclusive element borrows of one array turned out to
//                  name the same element (design rule A4)

#if defined(__GNUC__) || defined(__clang__)
#define SEEN_LINK_NORETURN __attribute__((noreturn, cold))
#else
#define SEEN_LINK_NORETURN
#endif

// Called by the inline instant check on a generation mismatch.
SEEN_LINK_NORETURN void seen_link_panic_stale(int64_t link);

// `requested`: 0 shared borrow, 1 exclusive borrow, 2 drop.
SEEN_LINK_NORETURN void seen_link_panic_borrowed(void* object, int64_t requested);

// Called by the inline disjointness compare when both indices are equal.
SEEN_LINK_NORETURN void seen_borrow_panic_overlap(int64_t first_index, int64_t second_index);

// Out-of-line form of the A4 check: panics `borrow.overlap` when
// first_index == second_index. Cost: one integer compare.
void seen_borrow_check_disjoint(int64_t first_index, int64_t second_index);

// Test and embedding hook. When a hook is installed the panic functions call
// it with the code ("link.stale", ...) and the full message before aborting;
// a hook that does not return (longjmp) turns the panic into a recoverable
// event for unit tests. The hook is per thread. Returns the previous hook.
typedef void (*SeenLinkPanicHook)(const char* code, const char* message);
SeenLinkPanicHook seen_link_set_panic_hook(SeenLinkPanicHook hook);

// ============================================================================
// Introspection
// ============================================================================

int64_t seen_link_abi_version(void);     // SEEN_LINK_ABI_VERSION
int64_t seen_link_abi_encoding(void);    // SEEN_LINK_ENCODING_PACKED48
int64_t seen_link_live_count(void);      // live link objects, calling thread
int64_t seen_link_retired_count(void);   // retired slots, calling thread
int64_t seen_link_reserved_bytes(void);  // segment bytes charged to the calling thread
int64_t seen_link_reclaimed_bytes(void); // retired bytes returned to the OS, calling thread

// ============================================================================
// Region routing (design 3.7, rule R1)
// ============================================================================
//
// Threading model. Routing state is a per-thread stack. A routed region is
// entered, allocated from, grown and exited by one thread only; a new thread
// starts with no routed region, so its allocations go to the heap whatever
// its parent was doing. Region-owned memory may be read from other threads
// while the region is alive (shared borrows in `parallel_for`), but only the
// owning thread may allocate, grow or release through it. This is the
// contract the compiler upholds with E_REGION_ESCAPE (region-bound values are
// not `Send`able to tasks).
//
// Routing applies to: seen_pool_alloc, seen_checked_malloc,
// seen_checked_realloc, seen_checked_aligned_alloc, array headers and array
// buffers, runtime string buffers, and the runtime containers (Vec, HashMap,
// BTreeMap, LinkedList, Map, SmallVec, ByteArray, ByteBuffer, primitive
// buffers), whose storage always follows their header. Routed blocks carry
// no header; the region is accounted per chunk. It does not apply to
// seen_link_alloc, to seen_try_malloc and the other fallible budget
// primitives when called directly, or to runtime-internal state.
//
// Allocation follows the owner, not the clock: growing a buffer that is
// region-owned stays in that buffer's region even inside `outside { }` or a
// nested region, growing a heap-owned buffer stays on the heap even while
// routing is active, and an empty array's first buffer goes where its header
// lives.

// Begin a routed region on the calling thread and make it the routing target.
// `initial_bytes` sizes the first chunk (<= 0 selects the default, 64 KiB);
// the region grows by further chunks as needed, so it never fails for lack of
// space while the Seen memory budget allows. `strategy` takes the
// SeenRegionStrategy values of seen_region.h; today every value behaves as
// bump allocation.
// Returns an opaque region handle for seen_region_scope_exit. Never NULL.
// Cost: one heap allocation.
void* seen_region_scope_enter(int64_t initial_bytes, int64_t strategy);

// Internal coroutine frame context: four pointer slots, independent task regions.
void seen_async_context_enter(void** context);
void seen_async_context_suspend(void** context);
void seen_async_context_resume(void** context);

// End a routed region: release every allocation made in it in one step and
// restore the routing target that was current when it was entered. `region`
// must be the innermost live routed region of the calling thread; anything
// else (wrong order, wrong thread, double exit) aborts.
// Cost: one heap free per chunk (chunks grow geometrically).
void seen_region_scope_exit(void* region);

// `outside { }` and `promote(v)`: switch the routing target to the allocator
// that encloses the current target (the next outer routed region, or the heap
// when there is none) and return a token for seen_region_outside_end.
// Nests: a second call steps out one more level.
int64_t seen_region_outside_begin(void);

// Restore the routing target saved by the matching seen_region_outside_begin.
// Aborts if `token` is not 0 and not a live routed region of this thread.
void seen_region_outside_end(int64_t token);

// Non-local exits (a `throw` or early exit that leaves several region blocks
// without running their exits one by one). Take both values where the
// handler is installed and pass them back at the landing site:
//   mark   = seen_region_scope_mark()     innermost live region, or 0
//   target = seen_region_route_target()   current routing target, or 0
// seen_region_scope_unwind exits every region entered after `mark`,
// innermost first, then restores `target`. Aborts if `mark` is not live.
int64_t seen_region_scope_mark(void);
int64_t seen_region_route_target(void);
void seen_region_scope_unwind(int64_t mark, int64_t target);

// Allocate directly from a routed region (no dispatch). `alignment` must be a
// power of two (<= 0 selects 16). Not zero-filled. Never NULL.
// Cost: bump pointer, one bounds compare.
void* seen_region_scope_alloc(void* region, int64_t size, int64_t alignment);

// 1 if `pointer` lies inside a live routed region of the calling thread.
// Cost: one thread-local load when no region is live; otherwise a range
// compare per chunk of each live region.
int64_t seen_region_owns(void* pointer);
/* Private validity of a typed inline owning place inside a routed allocation.
 * Missing records mean initialized, including an all-zero value. Heap places
 * always report live and ignore updates; their validity remains frame-local.
 * Both operations use the owning region (also in suspended task contexts).
 * A move updates every affected inline descendant with its own callback key;
 * a store revives the same subtree. No object/Array layout is changed. */
int64_t seen_region_inline_live(void* address, void (*cleanup)(int64_t));
void seen_region_inline_set_live(void* address, void (*cleanup)(int64_t), int64_t live);
void seen_region_inline_set_live_for_owner(void* owner, void* allocation, void* address, void (*cleanup)(int64_t), int64_t live);
void seen_region_inline_forget_allocation(void* allocation, int64_t bytes);
/* Immediate destruction suppresses recursive regional deferral. Its typed
 * cleanup bodies call begin_cleanup with their exact public drop callback:
 * dead records return 0; live records return 1 and become dead only during
 * immediate cleanup. Missing records and nonregional addresses are live. */
int64_t seen_region_inline_begin_cleanup(void* address, void (*cleanup)(int64_t));
void seen_region_drop_now(int64_t payload, void (*cleanup)(int64_t));


// Number of live routed regions on the calling thread.
int64_t seen_region_scope_depth(void);

// Bytes handed out by `region` so far, and the bytes it holds in chunks.
int64_t seen_region_scope_used(void* region);
int64_t seen_region_scope_reserved(void* region);

// Region-aware release for compiler-emitted frees: the counterpart of
// seen_checked_malloc / seen_checked_realloc. A region-owned pointer is left
// alone (the region releases it); a heap pointer is freed and `size` bytes
// are returned to the Seen memory budget. NULL is a no-op. The compiler must
// use this, never libc `free`, for any value that may have been allocated
// while a region was routing.
void seen_checked_free(void* pointer, int64_t size);

#ifdef __cplusplus
}
#endif

#endif // SEEN_LINK_H
