// Seen Link Runtime - link allocator, link checks and pins, region routing.
// ABI and documentation: seen_link.h, docs/design/safety-link-abi.md.
//
// This file is compiled in two ways:
//   - as part of seen_runtime.c (SEEN_LINK_IN_RUNTIME defined before the
//     include). Memory then comes from the Seen memory budget through the
//     three seen_link_raw_* hooks that seen_runtime.c defines, and the
//     routing fast paths below are used by seen_pool_alloc and friends.
//   - on its own (unit tests): the hooks fall back to malloc/free.
//
// Threading model, in one place:
//   - Link heaps are per thread. Links and linkable objects are thread
//     confined (design rule L5), so header and free-list updates take no lock
//     and are not atomic. Slabs are never freed. When a thread exits, its
//     heap (free lists and partly used slabs) is parked on a global list
//     under a mutex and adopted by the next thread that needs one (POSIX).
//   - Routed regions form a per-thread stack. Only the owning thread
//     allocates from, grows, releases into or exits a region. No locks.

#if !defined(SEEN_LINK_IN_RUNTIME) && !defined(_GNU_SOURCE) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1   // madvise, MAP_ANONYMOUS under -std=c11
#endif
#include "seen_link.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <pthread.h>
#include <sched.h>
#endif

#define SEEN_LINK_LIKELY(x)   __builtin_expect(!!(x), 1)
#define SEEN_LINK_UNLIKELY(x) __builtin_expect(!!(x), 0)
// Used by seen_runtime.c only; unreferenced in the stand-alone build.
#define SEEN_LINK_RUNTIME_ONLY __attribute__((unused))

// ============================================================================
// Memory hooks
// ============================================================================

#ifdef SEEN_LINK_IN_RUNTIME
// Defined by seen_runtime.c after the budget primitives.
static void* seen_link_raw_alloc(size_t bytes);            // NULL on failure
static void seen_link_raw_free(void* pointer, size_t bytes);
static void seen_link_raw_oom(const char* context, int64_t bytes);
// Take `bytes` out of the memory budget without freeing (memory parked in a
// cache), and put them back (0 when the budget refuses).
__attribute__((unused)) static void seen_link_raw_uncharge(size_t bytes);
__attribute__((unused)) static int seen_link_raw_recharge(size_t bytes);
#else
__attribute__((unused)) static void seen_link_raw_uncharge(size_t bytes) { (void)bytes; }
__attribute__((unused)) static int seen_link_raw_recharge(size_t bytes) { (void)bytes; return 1; }
static void* seen_link_raw_alloc(size_t bytes) { return malloc(bytes ? bytes : 1); }
static void seen_link_raw_free(void* pointer, size_t bytes) {
    (void)bytes;
    free(pointer);
}
static void seen_link_raw_oom(const char* context, int64_t bytes) {
    fprintf(stderr, "Seen allocation failure in %s requesting %lld bytes\n",
        context, (long long)bytes);
    abort();
}
#endif

static void seen_link_fatal(const char* message) {
    fprintf(stderr, "Seen runtime error: %s\n", message);
    fflush(stderr);
    abort();
}

// ============================================================================
// Panics
// ============================================================================

static _Thread_local SeenLinkPanicHook seen_link_panic_hook_tls;

SeenLinkPanicHook seen_link_set_panic_hook(SeenLinkPanicHook hook) {
    SeenLinkPanicHook previous = seen_link_panic_hook_tls;
    seen_link_panic_hook_tls = hook;
    return previous;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn, cold, format(printf, 2, 3)))
#endif
static void seen_link_panic(const char* code, const char* format, ...) {
    char message[256];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (seen_link_panic_hook_tls) seen_link_panic_hook_tls(code, message);
    fprintf(stderr, "PANIC: %s: %s\n", code, message);
    fflush(stderr);
    abort();
}

static inline SeenLinkHeader* seen_link_header(void* object) {
    return (SeenLinkHeader*)((char*)object - SEEN_LINK_HEADER_BYTES);
}

void seen_link_panic_stale(int64_t link) {
    uintptr_t address = (uintptr_t)((uint64_t)link & SEEN_LINK_ADDRESS_MASK);
    unsigned link_generation = (unsigned)((uint64_t)link >> SEEN_LINK_GENERATION_SHIFT);
    if (address == 0) {
        seen_link_panic("link.stale", "null link dereferenced");
    }
    unsigned slot_generation = seen_link_header((void*)address)->generation;
    seen_link_panic("link.stale",
        "link used after its object was dropped (object %p, link generation %u, slot generation %u%s)",
        (void*)address, link_generation, slot_generation,
        slot_generation == SEEN_LINK_GENERATION_RETIRED ? ", slot retired"
            : slot_generation == SEEN_LINK_GENERATION_NONE ? ", slot retired and reclaimed" : "");
}

void seen_link_panic_borrowed(void* object, int64_t requested) {
    const char* action = requested == 0 ? "take a shared borrow"
        : requested == 1 ? "take an exclusive borrow" : "drop";
    unsigned pins = object ? seen_link_header(object)->pins : 0;
    if (pins & SEEN_LINK_PIN_EXCLUSIVE) {
        seen_link_panic("link.borrowed",
            "cannot %s: the object is %s borrowed (object %p, exclusive borrow)",
            action, requested == 2 ? "still" : "already", object);
    }
    if (requested == 0) {
        seen_link_panic("link.borrowed",
            "cannot take a shared borrow: the shared borrow count is saturated (object %p, %u shared borrows)",
            object, pins);
    }
    seen_link_panic("link.borrowed",
        "cannot %s: the object is %s borrowed (object %p, %u shared borrow%s)",
        action, requested == 2 ? "still" : "already", object, pins,
        pins == 1 ? "" : "s");
}

void seen_borrow_panic_overlap(int64_t first_index, int64_t second_index) {
    seen_link_panic("borrow.overlap",
        "two exclusive element borrows name the same element (index %lld and index %lld)",
        (long long)first_index, (long long)second_index);
}

void seen_borrow_check_disjoint(int64_t first_index, int64_t second_index) {
    if (SEEN_LINK_UNLIKELY(first_index == second_index)) {
        seen_borrow_panic_overlap(first_index, second_index);
    }
}

// ============================================================================
// Link allocator
// ============================================================================
//
// Memory comes in segments of SEEN_LINK_SEGMENT_BYTES, each aligned to its
// own size, so the segment that holds an object is `object & ~(segment - 1)`.
// A segment serves one size class. Its first 256 bytes are the segment
// header (allocator metadata, never read by compiled code); slots follow:
//
//   segment + 248 + i*stride : SeenLinkHeader (8 bytes, part of the slot)
//   segment + 256 + i*stride : object         (stride - 8 payload bytes)
//
// so the per-object overhead is exactly the 8-byte header. Every stride is a
// multiple of 8, so objects are 8-byte aligned; a stride that is a multiple
// of 16 gives 16-byte aligned objects (seen_link_alloc_aligned).
//
// Ordinary segments are carved out of 2 MiB-aligned arenas so that the
// kernel can back hot link objects with transparent huge pages (a random
// walk over links is otherwise TLB-bound). An object too large for an
// ordinary segment gets a dedicated segment: one slot, its own mapping.
//
// Segments are never unmapped: reading the header through any link that was
// ever valid is a defined read for the life of the process.
//
// Free slots keep their header (the generation must survive) and hold the
// free-list link in the first 8 bytes of the object.
//
// Retirement and reclaim. A slot whose generation reaches
// SEEN_LINK_GENERATION_RETIRED is never handed out again. Each segment
// counts, per reclaim unit (max(4 KiB, OS page)), the slots overlapping that
// unit that are not retired. When the count of a unit reaches 0 every slot
// touching it is retired, so no live object and no free-list link lives
// there: the unit is reset to fresh zero pages (physical memory returned to
// the OS, bytes returned to the Seen memory budget) and is never written
// again. A header in a reset unit reads generation 0, which is never live,
// so stale links stay dead; the address range is never reused, so no other
// object can ever appear under an old link. Unit 0 holds the segment header
// and is never reset. See docs/design/safety-link-abi.md for the bound.

#include <stdatomic.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define SEEN_LINK_SEGMENT_MAGIC    0x474E4C53u            // "SLNG"
#define SEEN_LINK_SEGMENT_BYTES    ((size_t)256 << 10)
#define SEEN_LINK_SEGMENT_HEADER   256                    // first object offset
#define SEEN_LINK_FIRST_SLOT       (SEEN_LINK_SEGMENT_HEADER - SEEN_LINK_HEADER_BYTES)
#define SEEN_LINK_ARENA_BYTES      ((size_t)32 << 20)
#define SEEN_LINK_ARENA_ALIGNMENT  ((size_t)2 << 20)
#define SEEN_LINK_UNIT_MIN_SHIFT   12
#define SEEN_LINK_MAX_UNITS        (SEEN_LINK_SEGMENT_BYTES >> SEEN_LINK_UNIT_MIN_SHIFT)

// Size classes: 128 small classes (payload 8..1024 in steps of 8), 10 mid
// classes (strides 1.5 KiB..32 KiB) and 25 dedicated classes (strides
// 2^16..2^40, one object per segment).
#define SEEN_LINK_SMALL_CLASSES    128
#define SEEN_LINK_SMALL_MAX        1024
#define SEEN_LINK_MID_CLASSES      10
#define SEEN_LINK_DEDICATED_FIRST  (SEEN_LINK_SMALL_CLASSES + SEEN_LINK_MID_CLASSES)
#define SEEN_LINK_DEDICATED_SHIFT  16
#define SEEN_LINK_DEDICATED_CLASSES 25
#define SEEN_LINK_CLASS_COUNT      (SEEN_LINK_DEDICATED_FIRST + SEEN_LINK_DEDICATED_CLASSES)

static const uint32_t seen_link_mid_strides[SEEN_LINK_MID_CLASSES] = {
    1536, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768
};

typedef struct SeenLinkSegment {
    uint32_t magic;
    uint16_t class_index;
    uint8_t unit_shift;
    uint8_t dedicated;
    uint32_t stride;
    uint32_t slot_count;
    uint32_t carved;
    uint32_t reserved0;
    uint64_t stride_reciprocal;                  // floor(2^40 / stride) + 1
    size_t bytes;                                // charged to the budget
    uint16_t unretired[SEEN_LINK_MAX_UNITS];     // per reclaim unit
    struct SeenLinkSegment* all_next;          // immutable after publication
} SeenLinkSegment;

_Static_assert(sizeof(SeenLinkSegment) <= SEEN_LINK_FIRST_SLOT,
    "segment header must end before the first slot");

typedef struct SeenLinkHeap {
    void* free_list[SEEN_LINK_CLASS_COUNT];
    SeenLinkSegment* segment[SEEN_LINK_CLASS_COUNT];   // carving target
    int64_t live;
    int64_t retired;
    int64_t reserved_bytes;
    int64_t reclaimed_bytes;
    struct SeenLinkHeap* next_parked;
    // Memory accounting, read by any thread (seen_link_idle_capacity_bytes):
    // budget bytes this heap holds (its own struct and its segments, less
    // reclaimed units) and the strides of its live objects. Only the owning
    // thread writes them, with relaxed atomic stores.
    int64_t capacity_bytes;
    int64_t live_bytes;
    struct SeenLinkHeap* all_next;               // immutable after publication
} SeenLinkHeap;

// Every heap ever created, parked or not: heaps are never freed, so a leaked
// object of an exited thread stays counted.
static SeenLinkHeap* seen_link_all_heaps;

static inline void seen_link_account(int64_t* counter, int64_t delta) {
    __atomic_store_n(counter, *counter + delta, __ATOMIC_RELAXED);
}

static _Thread_local SeenLinkHeap* seen_link_heap_tls;
static _Thread_local size_t seen_route_external_inline_count_tls;

// ---------------------------------------------------------------------------
// Operating-system memory
// ---------------------------------------------------------------------------

static size_t seen_link_os_page(void) {
#if defined(_WIN32)
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return (size_t)info.dwPageSize;
#else
    long page = sysconf(_SC_PAGESIZE);
    return page > 0 ? (size_t)page : 4096;
#endif
}

// Reserve and commit `bytes` aligned to `alignment` (a power of two, at
// least the page size). Untouched pages cost no physical memory.
static void* seen_link_os_map_aligned(size_t bytes, size_t alignment) {
#if defined(_WIN32)
    for (int attempt = 0; attempt < 64; attempt++) {
        char* probe = (char*)VirtualAlloc(NULL, bytes + alignment, MEM_RESERVE, PAGE_NOACCESS);
        if (!probe) return NULL;
        uintptr_t aligned = ((uintptr_t)probe + alignment - 1) & ~(uintptr_t)(alignment - 1);
        VirtualFree(probe, 0, MEM_RELEASE);
        void* mapped = VirtualAlloc((void*)aligned, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (mapped) return mapped;
    }
    return NULL;
#else
    size_t span = bytes + alignment;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(__linux__) && defined(MAP_NORESERVE)
    flags |= MAP_NORESERVE;
#endif
    char* raw = (char*)mmap(NULL, span, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (raw == (char*)MAP_FAILED) return NULL;
    uintptr_t aligned = ((uintptr_t)raw + alignment - 1) & ~(uintptr_t)(alignment - 1);
    size_t head = (size_t)(aligned - (uintptr_t)raw);
    size_t tail = span - head - bytes;
    if (head) munmap(raw, head);
    if (tail) munmap((char*)aligned + bytes, tail);
    return (void*)aligned;
#endif
}

// Replace [address, address + bytes) with fresh zero pages and give the old
// physical pages back to the OS. The range stays mapped and readable.
static void seen_link_os_reset(void* address, size_t bytes) {
#if defined(_WIN32)
    if (!VirtualFree(address, bytes, MEM_DECOMMIT) ||
        !VirtualAlloc(address, bytes, MEM_COMMIT, PAGE_READWRITE)) {
        seen_link_fatal("link allocator: cannot reset retired pages");
    }
#elif defined(__linux__)
    // Private anonymous memory reads back as zero after MADV_DONTNEED, and
    // the mapping (VMA) is unchanged, so repeated resets never fragment it.
    if (madvise(address, bytes, MADV_DONTNEED) != 0) {
        seen_link_fatal("link allocator: cannot reset retired pages");
    }
#else
    // macOS and other BSDs: MADV_DONTNEED does not promise zero pages; a
    // fixed anonymous remap does.
    void* fresh = mmap(address, bytes, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (fresh != address) seen_link_fatal("link allocator: cannot reset retired pages");
#endif
}

static void seen_link_check_address_bits(const void* base, size_t bytes) {
    if ((((uint64_t)(uintptr_t)base + bytes) >> SEEN_LINK_ADDRESS_BITS) != 0) {
        seen_link_fatal("link allocator: address does not fit in 48 bits; rebuild with SEEN_LINK_FAT");
    }
}

// ---------------------------------------------------------------------------
// Arenas (shared by all threads; slow path only)
// ---------------------------------------------------------------------------

static atomic_flag seen_link_arena_lock = ATOMIC_FLAG_INIT;
static char* seen_link_arena_cursor;
static char* seen_link_arena_end;
// All segments stay mapped, including retired/parked objects. This cold
// provenance index never reads a guessed header near an arbitrary pointer.
static SeenLinkSegment* seen_link_all_segments;

static void seen_link_arena_enter(void) {
    while (atomic_flag_test_and_set_explicit(&seen_link_arena_lock, memory_order_acquire)) {
#if defined(_WIN32)
        SwitchToThread();
#else
        sched_yield();
#endif
    }
}

static void seen_link_arena_leave(void) {
    atomic_flag_clear_explicit(&seen_link_arena_lock, memory_order_release);
}

int64_t seen_link_owns_storage(void* pointer) {
    if (!pointer) return 0;
    uintptr_t address = (uintptr_t)pointer;
    int64_t owned = 0;
    seen_link_arena_enter();
    for (SeenLinkSegment* segment = seen_link_all_segments; segment;
         segment = segment->all_next) {
        uintptr_t base = (uintptr_t)segment;
        if (address >= base && address - base < segment->bytes) {
            owned = 1;
            break;
        }
    }
    seen_link_arena_leave();
    return owned;
}

// One ordinary segment, committed and zero-filled, or NULL.
static SeenLinkSegment* seen_link_arena_segment(void) {
    seen_link_arena_enter();
    if (seen_link_arena_cursor == seen_link_arena_end) {
        char* arena = (char*)seen_link_os_map_aligned(SEEN_LINK_ARENA_BYTES,
            SEEN_LINK_ARENA_ALIGNMENT);
        if (!arena) {
            seen_link_arena_leave();
            return NULL;
        }
        seen_link_check_address_bits(arena, SEEN_LINK_ARENA_BYTES);
#if defined(__linux__) && defined(MADV_HUGEPAGE)
        (void)madvise(arena, SEEN_LINK_ARENA_BYTES, MADV_HUGEPAGE);
#endif
        seen_link_arena_cursor = arena;
        seen_link_arena_end = arena + SEEN_LINK_ARENA_BYTES;
    }
    SeenLinkSegment* segment = (SeenLinkSegment*)seen_link_arena_cursor;
    seen_link_arena_cursor += SEEN_LINK_SEGMENT_BYTES;
    seen_link_arena_leave();
    return segment;
}

// ---------------------------------------------------------------------------
// Per-thread heaps
// ---------------------------------------------------------------------------

#if !defined(_WIN32)
static pthread_mutex_t seen_link_parked_lock = PTHREAD_MUTEX_INITIALIZER;
static SeenLinkHeap* seen_link_parked_heaps;
static pthread_key_t seen_link_heap_key;
static pthread_once_t seen_link_heap_key_once = PTHREAD_ONCE_INIT;

static void seen_link_heap_park(void* value) {
    SeenLinkHeap* heap = (SeenLinkHeap*)value;
    if (!heap) return;
    pthread_mutex_lock(&seen_link_parked_lock);
    heap->next_parked = seen_link_parked_heaps;
    seen_link_parked_heaps = heap;
    pthread_mutex_unlock(&seen_link_parked_lock);
}

static void seen_link_heap_key_create(void) {
    if (pthread_key_create(&seen_link_heap_key, seen_link_heap_park) != 0) {
        seen_link_fatal("link allocator: cannot create the thread-exit key");
    }
}
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline, cold))
#endif
static SeenLinkHeap* seen_link_heap_create(void) {
    SeenLinkHeap* heap = NULL;
#if !defined(_WIN32)
    pthread_once(&seen_link_heap_key_once, seen_link_heap_key_create);
    pthread_mutex_lock(&seen_link_parked_lock);
    heap = seen_link_parked_heaps;
    if (heap) seen_link_parked_heaps = heap->next_parked;
    pthread_mutex_unlock(&seen_link_parked_lock);
#endif
    if (!heap) {
        heap = (SeenLinkHeap*)seen_link_raw_alloc(sizeof(SeenLinkHeap));
        if (!heap) seen_link_raw_oom("link allocator heap", (int64_t)sizeof(SeenLinkHeap));
        memset(heap, 0, sizeof(SeenLinkHeap));
        seen_link_account(&heap->capacity_bytes, (int64_t)sizeof(SeenLinkHeap));
        SeenLinkHeap* head = __atomic_load_n(&seen_link_all_heaps, __ATOMIC_RELAXED);
        do {
            heap->all_next = head;
        } while (!__atomic_compare_exchange_n(&seen_link_all_heaps, &head, heap,
            1, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    }
    heap->next_parked = NULL;
#if !defined(_WIN32)
    pthread_setspecific(seen_link_heap_key, heap);
#endif
    seen_link_heap_tls = heap;
    return heap;
}

static inline SeenLinkHeap* seen_link_heap(void) {
    SeenLinkHeap* heap = seen_link_heap_tls;
    if (SEEN_LINK_UNLIKELY(!heap)) heap = seen_link_heap_create();
    return heap;
}

// ---------------------------------------------------------------------------
// Size classes and segments
// ---------------------------------------------------------------------------

static inline size_t seen_link_class_stride(unsigned class_index) {
    if (class_index < SEEN_LINK_SMALL_CLASSES) return ((size_t)class_index + 1) * 8 + 8;
    if (class_index < SEEN_LINK_DEDICATED_FIRST) {
        return seen_link_mid_strides[class_index - SEEN_LINK_SMALL_CLASSES];
    }
    return (size_t)1 << (SEEN_LINK_DEDICATED_SHIFT + (class_index - SEEN_LINK_DEDICATED_FIRST));
}

// Classes above the small range (rare; kept out of line).
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static unsigned seen_link_class_for_large(int64_t size) {
    uint64_t need = (uint64_t)size + 8;
    for (unsigned i = 0; i < SEEN_LINK_MID_CLASSES; i++) {
        if (need <= seen_link_mid_strides[i]) return SEEN_LINK_SMALL_CLASSES + i;
    }
    for (unsigned i = 0; i < SEEN_LINK_DEDICATED_CLASSES; i++) {
        if (need <= ((uint64_t)1 << (SEEN_LINK_DEDICATED_SHIFT + i))) {
            return SEEN_LINK_DEDICATED_FIRST + i;
        }
    }
    seen_link_raw_oom("link allocator (object too large)", size);
    return 0;
}

// Class for `size` payload bytes. `align16` requests a stride that is a
// multiple of 16 (all mid and dedicated strides are).
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
static inline unsigned seen_link_class_for(int64_t size, int align16) {
    if (size < 8) size = 8;
    if (SEEN_LINK_LIKELY(size <= SEEN_LINK_SMALL_MAX)) {
        int64_t payload = align16 ? ((size + 8 + 15) & ~(int64_t)15) - 8 : (size + 7) & ~(int64_t)7;
        if (SEEN_LINK_LIKELY(payload <= SEEN_LINK_SMALL_MAX)) return (unsigned)(payload / 8) - 1;
    }
    return seen_link_class_for_large(size);
}

static unsigned seen_link_unit_shift(void) {
    size_t page = seen_link_os_page();
    unsigned shift = SEEN_LINK_UNIT_MIN_SHIFT;
    while (((size_t)1 << shift) < page && ((size_t)1 << shift) < SEEN_LINK_SEGMENT_BYTES) shift++;
    return shift;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline, cold))
#endif
static SeenLinkSegment* seen_link_segment_create(SeenLinkHeap* heap, unsigned class_index) {
    size_t stride = seen_link_class_stride(class_index);
    int dedicated = class_index >= SEEN_LINK_DEDICATED_FIRST;
    size_t page = seen_link_os_page();
    size_t bytes = SEEN_LINK_SEGMENT_BYTES;
    if (dedicated) bytes = (SEEN_LINK_FIRST_SLOT + stride + page - 1) & ~(page - 1);
    if (!seen_link_raw_recharge(bytes)) {
        seen_link_raw_oom("link allocator segment", (int64_t)bytes);
    }
    SeenLinkSegment* segment = dedicated
        ? (SeenLinkSegment*)seen_link_os_map_aligned(bytes, SEEN_LINK_SEGMENT_BYTES)
        : seen_link_arena_segment();
    if (!segment) {
        seen_link_raw_uncharge(bytes);
        seen_link_raw_oom("link allocator segment", (int64_t)bytes);
    }
    if (dedicated) seen_link_check_address_bits(segment, bytes);
#if defined(_WIN32)
    if (!dedicated && !VirtualAlloc(segment, bytes, MEM_COMMIT, PAGE_READWRITE)) {
        seen_link_raw_uncharge(bytes);
        seen_link_raw_oom("link allocator segment", (int64_t)bytes);
    }
#endif
    segment->magic = SEEN_LINK_SEGMENT_MAGIC;
    segment->class_index = (uint16_t)class_index;
    segment->unit_shift = (uint8_t)seen_link_unit_shift();
    segment->dedicated = (uint8_t)dedicated;
    segment->stride = (uint32_t)(dedicated ? 0 : stride);
    segment->slot_count = dedicated ? 1 : (uint32_t)((bytes - SEEN_LINK_FIRST_SLOT) / stride);
    segment->carved = 0;
    segment->stride_reciprocal = dedicated ? 0 : (((uint64_t)1 << 40) / stride) + 1;
    segment->bytes = bytes;
    if (!dedicated) {
        unsigned shift = segment->unit_shift;
        for (uint32_t i = 0; i < segment->slot_count; i++) {
            size_t start = SEEN_LINK_FIRST_SLOT + (size_t)i * stride;
            size_t last = start + stride - 1;
            for (size_t unit = start >> shift; unit <= (last >> shift); unit++) {
                segment->unretired[unit]++;
            }
        }
    }
    heap->reserved_bytes += (int64_t)bytes;
    seen_link_account(&heap->capacity_bytes, (int64_t)bytes);
    // Header page is never reclaimed. Publish only fully initialized range
    // metadata; allocation/free fast paths do not touch this chain.
    seen_link_arena_enter();
    segment->all_next = seen_link_all_segments;
    seen_link_all_segments = segment;
    seen_link_arena_leave();
    return segment;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void* seen_link_alloc_slow(SeenLinkHeap* heap, unsigned class_index) {
    SeenLinkSegment* segment = heap->segment[class_index];
    if (!segment || segment->carved == segment->slot_count) {
        segment = seen_link_segment_create(heap, class_index);
        heap->segment[class_index] = segment;
    }
    size_t stride = seen_link_class_stride(class_index);
    void* object = (char*)segment + SEEN_LINK_SEGMENT_HEADER + (size_t)segment->carved * stride;
    segment->carved++;
    SeenLinkHeader* header = seen_link_header(object);
    header->generation = SEEN_LINK_GENERATION_FIRST;
    header->pins = 0;
    header->owner_index = SEEN_LINK_NO_OWNER;
    heap->live++;
    seen_link_account(&heap->live_bytes, (int64_t)stride);
    return object;
}

static inline void* seen_link_alloc_class(unsigned class_index) {
    SeenLinkHeap* heap = seen_link_heap();
    void* object = heap->free_list[class_index];
    if (SEEN_LINK_LIKELY(object != NULL)) {
        memcpy(&heap->free_list[class_index], object, sizeof(void*));
        SeenLinkHeader* header = seen_link_header(object);
        header->pins = 0;
        header->owner_index = SEEN_LINK_NO_OWNER;
        heap->live++;
        seen_link_account(&heap->live_bytes,
            (int64_t)seen_link_class_stride(class_index));
        return object;
    }
    return seen_link_alloc_slow(heap, class_index);
}

void* seen_link_alloc(int64_t size) {
    return seen_link_alloc_class(seen_link_class_for(size, 0));
}

void* seen_link_alloc_aligned(int64_t size, int64_t alignment) {
    // Every segment's first object is 256-aligned. Selecting a stride
    // divisible by alignment preserves that property in both carved and
    // recycled slots, without changing the eight-byte object header.
    if (alignment < 1 || alignment > SEEN_LINK_OBJECT_ALIGNMENT_MAX ||
        (alignment & (alignment - 1)) != 0) {
        seen_link_fatal("seen_link_alloc_aligned: alignment must be a power of two from 1 through 256");
    }
    if (alignment <= 8) return seen_link_alloc_class(seen_link_class_for(size, 0));
    if (alignment == 16) return seen_link_alloc_class(seen_link_class_for(size, 1));
    unsigned class_index = seen_link_class_for(size, 0);
    while (class_index < SEEN_LINK_CLASS_COUNT) {
        if ((seen_link_class_stride(class_index) & ((size_t)alignment - 1)) == 0) {
            return seen_link_alloc_class(class_index);
        }
        ++class_index;
    }
    seen_link_raw_oom("link allocator (aligned object too large)", size);
    return NULL;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline, cold, noreturn))
#endif
static void seen_link_not_an_object(void* object, const char* operation) {
    fprintf(stderr, "Seen runtime error: %s: %p is not a link object\n", operation, object);
    fflush(stderr);
    abort();
}

// The segment of a carved slot, or abort. Every pointer the allocator ever
// returned passes; any other address inside a link segment is rejected. A
// pointer outside every link segment may fault on the segment-header read
// instead of reaching the message (compiler-emitted frees only pass owners).
//
// One test covers both kinds of segment: a dedicated segment stores stride 0
// and reciprocal 0, so index is 0 and `index * stride == offset` holds only
// for its single object. Strides are multiples of 8 and the first object is
// 16-byte aligned, so the same test also rejects misaligned pointers.
// offset < 2^18 and stride >= 16, so (offset * reciprocal) >> 40 is exactly
// offset / stride (the error stays below 1 while offset < 2^40 / stride).
static inline SeenLinkSegment* seen_link_segment_of(void* object, const char* operation) {
    uintptr_t address = (uintptr_t)object;
    SeenLinkSegment* segment =
        (SeenLinkSegment*)(address & ~(uintptr_t)(SEEN_LINK_SEGMENT_BYTES - 1));
    uintptr_t first = (uintptr_t)segment + SEEN_LINK_SEGMENT_HEADER;
    uint64_t offset = (uint64_t)(address - first);
    uint64_t index = (offset * segment->stride_reciprocal) >> 40;
    if (SEEN_LINK_UNLIKELY((segment->magic != SEEN_LINK_SEGMENT_MAGIC) |
        (address < first) | (index * segment->stride != offset) |
        (index >= segment->carved))) {
        seen_link_not_an_object(object, operation);
    }
    return segment;
}

static void seen_link_reclaim(SeenLinkHeap* heap, char* address, size_t bytes) {
    seen_link_os_reset(address, bytes);
    seen_link_raw_uncharge(bytes);
    heap->reserved_bytes -= (int64_t)bytes;
    seen_link_account(&heap->capacity_bytes, -(int64_t)bytes);
    heap->reclaimed_bytes += (int64_t)bytes;
}

// The slot of `object` has used its last generation: count it out of every
// reclaim unit it overlaps and reset the units nobody can use any more.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline, cold))
#endif
static void seen_link_retire(SeenLinkHeap* heap, SeenLinkSegment* segment, void* object) {
    heap->retired++;
    unsigned shift = segment->unit_shift;
    size_t unit_bytes = (size_t)1 << shift;
    if (segment->dedicated) {
        // Keep unit 0 (segment and slot headers); return the rest.
        if (segment->bytes > unit_bytes) {
            seen_link_reclaim(heap, (char*)segment + unit_bytes, segment->bytes - unit_bytes);
        }
        return;
    }
    size_t start = (size_t)((char*)object - (char*)segment) - SEEN_LINK_HEADER_BYTES;
    size_t last = start + segment->stride - 1;
    for (size_t unit = start >> shift; unit <= (last >> shift); unit++) {
        if (--segment->unretired[unit] == 0 && unit != 0) {
            seen_link_reclaim(heap, (char*)segment + (unit << shift), unit_bytes);
        }
    }
}

void seen_link_free(void* object) {
    if (!object) return;
    SeenLinkSegment* segment = seen_link_segment_of(object, "seen_link_free");
    SeenLinkHeader* header = seen_link_header(object);
    unsigned pins = header->pins;
    unsigned generation = header->generation;
    if (SEEN_LINK_UNLIKELY(pins != 0 || generation == SEEN_LINK_GENERATION_NONE)) {
        if (pins == SEEN_LINK_PIN_FREE || generation == SEEN_LINK_GENERATION_NONE ||
            generation == SEEN_LINK_GENERATION_RETIRED) {
            fprintf(stderr, "Seen runtime error: seen_link_free: double free of link object %p\n", object);
            fflush(stderr);
            abort();
        }
        seen_link_panic_borrowed(object, 2);
    }
    if (SEEN_LINK_UNLIKELY(seen_route_external_inline_count_tls != 0))
        seen_region_inline_forget_allocation(object, 0);
    SeenLinkHeap* heap = seen_link_heap();
    generation += 1u;
    header->generation = (uint16_t)generation;
    header->pins = SEEN_LINK_PIN_FREE;
    heap->live--;
    seen_link_account(&heap->live_bytes,
        -(int64_t)seen_link_class_stride(segment->class_index));
    if (SEEN_LINK_UNLIKELY(generation >= SEEN_LINK_GENERATION_RETIRED)) {
        // Generation space exhausted: this slot is never handed out again,
        // so no link can ever match it.
        seen_link_retire(heap, segment, object);
        return;
    }
    unsigned class_index = segment->class_index;
    memcpy(object, &heap->free_list[class_index], sizeof(void*));
    heap->free_list[class_index] = object;
}

int64_t seen_link_make(void* object) {
    if (!object) return SEEN_LINK_NULL;
    (void)seen_link_segment_of(object, "seen_link_make");
    SeenLinkHeader* header = seen_link_header(object);
    if (SEEN_LINK_UNLIKELY(header->pins == SEEN_LINK_PIN_FREE ||
        header->generation == SEEN_LINK_GENERATION_NONE ||
        header->generation == SEEN_LINK_GENERATION_RETIRED)) {
        fprintf(stderr, "Seen runtime error: seen_link_make: %p is not a live link object\n", object);
        fflush(stderr);
        abort();
    }
    return (int64_t)(((uint64_t)header->generation << SEEN_LINK_GENERATION_SHIFT) |
        (uint64_t)(uintptr_t)object);
}

// 1 when the link names a live object. The header read is always defined for
// a link that was ever valid because slabs are permanent.
static inline int seen_link_matches(int64_t link, void** object) {
    uintptr_t address = (uintptr_t)((uint64_t)link & SEEN_LINK_ADDRESS_MASK);
    *object = (void*)address;
    if (SEEN_LINK_UNLIKELY(address == 0)) return 0;
    return seen_link_header((void*)address)->generation ==
        (uint16_t)((uint64_t)link >> SEEN_LINK_GENERATION_SHIFT);
}

void* seen_link_check(int64_t link) {
    void* object;
    if (SEEN_LINK_UNLIKELY(!seen_link_matches(link, &object))) seen_link_panic_stale(link);
    return object;
}

int64_t seen_link_is_alive(int64_t link) {
    void* object;
    return seen_link_matches(link, &object) ? 1 : 0;
}

void* seen_link_get(int64_t link) {
    void* object;
    return seen_link_matches(link, &object) ? object : NULL;
}

void seen_link_object_pin_shared(void* object) {
    SeenLinkHeader* header = seen_link_header(object);
    unsigned pins = header->pins;
    // One compare covers both conflicts: the exclusive bit and a full count
    // (and the free-slot marker) are all >= SEEN_LINK_PIN_SHARED_MAX.
    if (SEEN_LINK_UNLIKELY(pins >= SEEN_LINK_PIN_SHARED_MAX)) seen_link_panic_borrowed(object, 0);
    header->pins = (uint16_t)(pins + 1u);
}

void seen_link_object_pin_exclusive(void* object) {
    SeenLinkHeader* header = seen_link_header(object);
    if (SEEN_LINK_UNLIKELY(header->pins != 0)) seen_link_panic_borrowed(object, 1);
    header->pins = SEEN_LINK_PIN_EXCLUSIVE;
}

void* seen_link_pin_shared(int64_t link) {
    void* object = seen_link_check(link);
    seen_link_object_pin_shared(object);
    return object;
}

void* seen_link_pin_exclusive(int64_t link) {
    void* object = seen_link_check(link);
    seen_link_object_pin_exclusive(object);
    return object;
}

void seen_link_release_shared(void* object) {
    SeenLinkHeader* header = seen_link_header(object);
    unsigned pins = header->pins;
    if (SEEN_LINK_UNLIKELY(pins == 0 || pins > SEEN_LINK_PIN_SHARED_MAX)) {
        seen_link_fatal("seen_link_release_shared: no shared borrow is held (unbalanced release)");
    }
    header->pins = (uint16_t)(pins - 1u);
}

void seen_link_release_exclusive(void* object) {
    SeenLinkHeader* header = seen_link_header(object);
    if (SEEN_LINK_UNLIKELY(header->pins != SEEN_LINK_PIN_EXCLUSIVE)) {
        seen_link_fatal("seen_link_release_exclusive: no exclusive borrow is held (unbalanced release)");
    }
    header->pins = 0;
}

int64_t seen_link_owner_index(void* object) {
    uint32_t index = seen_link_header(object)->owner_index;
    return index == SEEN_LINK_NO_OWNER ? -1 : (int64_t)index;
}

void seen_link_set_owner_index(void* object, int64_t index) {
    if (index == -1) {
        seen_link_header(object)->owner_index = SEEN_LINK_NO_OWNER;
        return;
    }
    if (index < 0 || index >= (int64_t)SEEN_LINK_NO_OWNER) {
        seen_link_fatal("seen_link_set_owner_index: index out of range");
    }
    seen_link_header(object)->owner_index = (uint32_t)index;
}

int64_t seen_link_abi_version(void) { return SEEN_LINK_ABI_VERSION; }
int64_t seen_link_abi_encoding(void) { return SEEN_LINK_ENCODING_PACKED48; }
int64_t seen_link_live_count(void) {
    return seen_link_heap_tls ? seen_link_heap_tls->live : 0;
}
int64_t seen_link_retired_count(void) {
    return seen_link_heap_tls ? seen_link_heap_tls->retired : 0;
}
int64_t seen_link_reserved_bytes(void) {
    return seen_link_heap_tls ? seen_link_heap_tls->reserved_bytes : 0;
}
int64_t seen_link_reclaimed_bytes(void) {
    return seen_link_heap_tls ? seen_link_heap_tls->reclaimed_bytes : 0;
}

// Budget bytes the link allocator holds beyond its live objects, over every
// heap: slab capacity not handed out, free slots and heap metadata. The
// runtime reports these as reserved, not used, as it does for pool slabs; a
// live (including leaked) link object stays in used bytes.
SEEN_LINK_RUNTIME_ONLY static int64_t seen_link_idle_capacity_bytes(void) {
    int64_t idle = 0;
    SeenLinkHeap* heap = __atomic_load_n(&seen_link_all_heaps, __ATOMIC_ACQUIRE);
    while (heap) {
        idle += __atomic_load_n(&heap->capacity_bytes, __ATOMIC_RELAXED) -
            __atomic_load_n(&heap->live_bytes, __ATOMIC_RELAXED);
        heap = heap->all_next;
    }
    return idle;
}

// ============================================================================
// Region routing
// ============================================================================
//
// A routed region is a chain of chunks. The region record lives at the start
// of its first chunk, so entering a region is one allocation. Blocks are
// bump-allocated with no per-block header, so a 32-byte object costs 32
// bytes. Memory is accounted per chunk: a chunk is charged to the Seen memory
// budget when it is obtained and credited when the region ends. Release
// functions recognise region-owned pointers before they touch the budget and
// do nothing, so a "released" block keeps its chunk's charge until the region
// ends, which is when the memory really comes back.

#define SEEN_ROUTE_REGION_MAGIC   0x5345454E52474E31ull   // "SEENRGN1"
#define SEEN_ROUTE_DEFAULT_BYTES  65536
#define SEEN_ROUTE_MIN_BYTES      1024
#define SEEN_ROUTE_MAX_CHUNK      ((size_t)64 << 20)
#define SEEN_ROUTE_MAX_REQUEST    ((int64_t)1 << 46)

typedef struct SeenRouteChunk {
    struct SeenRouteChunk* older;   // previously filled chunk
    size_t bytes;                   // size of the whole allocation
    char* begin;                    // first payload byte
    char* cursor;                   // next free byte
    char* end;                      // one past the allocation
} SeenRouteChunk;

typedef struct SeenRouteValueFinalizer {
    struct SeenRouteValueFinalizer* older;
    struct SeenRouteValueFinalizer* next_hash;
    void* payload;
    void (*destroy_fields)(int64_t);
} SeenRouteValueFinalizer;

/* Only partially moved inline fields need validity metadata. It belongs to
 * the region, never to a function frame: deferred teardown may run after the
 * function that moved a field has returned. The typed cleanup identity is
 * part of the key because a first field can share its parent's address. */
typedef struct SeenRouteInlinePlace {
    struct SeenRouteInlinePlace* next;
    void* address;
    void* allocation; // actual containing allocation, including zero-size END places
    void (*cleanup)(int64_t);
    int64_t live;
    int external; // address is outside the owning region
} SeenRouteInlinePlace;

typedef struct SeenRouteRegion {
    uint64_t magic;
    struct SeenRouteRegion* below;         // next outer live region of this thread
    struct SeenRouteRegion* all_older;     // ownership discovery, including suspended tasks
    struct SeenRouteRegion* all_newer;
    struct SeenRouteRegion* saved_target;  // routing target to restore on exit
    SeenRouteChunk* chunk;                 // newest chunk
    char* last_block;                      // newest block, always in `chunk`
    size_t next_chunk_bytes;
    uintptr_t low;                         // address bounds over all chunks
    uintptr_t high;
    int64_t used;
    int64_t reserved;
    int64_t strategy;
    SeenRouteValueFinalizer* value_finalizers;      // newest queued first
    SeenRouteValueFinalizer** cleanup_buckets;
    size_t cleanup_bucket_count;
    size_t cleanup_count;
    SeenRouteInlinePlace** inline_place_buckets;
    size_t inline_place_bucket_count;
    size_t inline_place_count;
    size_t external_inline_count;
    SeenRouteInlinePlace* inline_place_free;
    SeenRouteChunk first;                  // header of the first chunk
} SeenRouteRegion;

// Innermost live routed region of this thread (NULL: none), the region new
// allocations go to (NULL: the heap), and address bounds over every chunk of
// every live region, for a fast "not ours" answer.
static _Thread_local SeenRouteRegion* seen_route_live_tls;
static _Thread_local uint32_t seen_route_immediate_cleanup_depth_tls;
// Scoped tokens, never object-address metadata. A continuation entered from
// this region's finalizer may finish that region's fields synchronously; an
// unrelated live/outer region retains ordinary deferred alias semantics.
static _Thread_local SeenRouteRegion* seen_route_finalizing_tls;
static _Thread_local SeenRouteRegion* seen_route_chain_cleanup_tls;
static _Thread_local SeenRouteRegion* seen_route_all_tls;
static _Thread_local SeenRouteRegion* seen_route_target_tls;
static _Thread_local uintptr_t seen_route_low_tls;
static _Thread_local uintptr_t seen_route_high_tls;

static inline uintptr_t seen_route_align_up(uintptr_t value, uintptr_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

static void seen_route_refresh_bounds(void) {
    uintptr_t low = UINTPTR_MAX;
    uintptr_t high = 0;
    for (SeenRouteRegion* region = seen_route_all_tls; region; region = region->all_older) {
        if (region->low < low) low = region->low;
        if (region->high > high) high = region->high;
    }
    seen_route_low_tls = low;
    seen_route_high_tls = high;
}

/* Four pointer slots belong to the coroutine frame, not thread-local storage.
 * Each task has an independent region stack; a resume may have a new caller. */
void seen_async_context_enter(void** context) {
    context[0] = seen_route_live_tls;
    context[1] = seen_route_target_tls;
    context[2] = NULL;
    context[3] = NULL;
    seen_route_live_tls = NULL;
    seen_route_target_tls = NULL;
}

void seen_async_context_suspend(void** context) {
    context[2] = seen_route_live_tls;
    context[3] = seen_route_target_tls;
    seen_route_live_tls = context[0];
    seen_route_target_tls = context[1];
}

void seen_async_context_resume(void** context) {
    context[0] = seen_route_live_tls;
    context[1] = seen_route_target_tls;
    seen_route_live_tls = context[2];
    seen_route_target_tls = context[3];
}

static void seen_route_note_chunk(SeenRouteRegion* region, SeenRouteChunk* chunk) {
    uintptr_t begin = (uintptr_t)chunk->begin;
    uintptr_t end = (uintptr_t)chunk->end;
    if (begin < region->low) region->low = begin;
    if (end > region->high) region->high = end;
    if (begin < seen_route_low_tls) seen_route_low_tls = begin;
    if (end > seen_route_high_tls) seen_route_high_tls = end;
    region->reserved += (int64_t)chunk->bytes;
}

// The live region of this thread that owns `pointer`, or NULL.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static SeenRouteRegion* seen_route_owner_slow(const void* pointer) {
    uintptr_t address = (uintptr_t)pointer;
    if (address < seen_route_low_tls || address >= seen_route_high_tls) return NULL;
    for (SeenRouteRegion* region = seen_route_all_tls; region; region = region->all_older) {
        if (address < region->low || address >= region->high) continue;
        for (SeenRouteChunk* chunk = region->chunk; chunk; chunk = chunk->older) {
            if (address >= (uintptr_t)chunk->begin && address < (uintptr_t)chunk->end) {
                return region;
            }
        }
    }
    return NULL;
}

static inline SeenRouteRegion* seen_route_owner(const void* pointer) {
    if (SEEN_LINK_LIKELY(seen_route_all_tls == NULL)) return NULL;
    return seen_route_owner_slow(pointer);
}

static inline int seen_route_valid_alignment(int64_t alignment) {
    return alignment >= 1 && alignment <= 65536 && (alignment & (alignment - 1)) == 0;
}

// Per-thread cache of released overflow chunks. Large chunks come from mmap,
// so without it every region that outgrows its first chunk pays a page fault
// per 4 KiB again. Parked chunks are not charged to the memory budget. The
// cache is bounded and is freed when the thread exits (POSIX; there is no
// cache on Windows, where the thread-exit hook is unavailable).
#define SEEN_ROUTE_CACHE_MAX_BYTES  ((size_t)16 << 20)
#define SEEN_ROUTE_CACHE_MAX_CHUNKS 16

#if !defined(_WIN32)
static _Thread_local SeenRouteChunk* seen_route_cache_tls;
static _Thread_local size_t seen_route_cache_bytes_tls;
static _Thread_local int seen_route_cache_count_tls;
// Set when a chunk is parked; cleared once parked pages are purged.
// Whether parked chunks are purged (not under AddressSanitizer, which
// tracks the pages itself); only then is the dirty flag kept.
#if defined(__SANITIZE_ADDRESS__)
#define SEEN_ROUTE_CACHE_PURGE 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SEEN_ROUTE_CACHE_PURGE 0
#endif
#endif
#if !defined(SEEN_ROUTE_CACHE_PURGE) && defined(__linux__) && defined(MADV_DONTNEED)
#define SEEN_ROUTE_CACHE_PURGE 1
#endif
#ifndef SEEN_ROUTE_CACHE_PURGE
#define SEEN_ROUTE_CACHE_PURGE 0
#endif
#if SEEN_ROUTE_CACHE_PURGE
static _Thread_local int seen_route_cache_dirty_tls;
#endif
static pthread_key_t seen_route_cache_key;
static pthread_once_t seen_route_cache_key_once = PTHREAD_ONCE_INIT;

static void seen_route_cache_drop(void* unused) {
    (void)unused;
    SeenRouteChunk* chunk = seen_route_cache_tls;
    seen_route_cache_tls = NULL;
    seen_route_cache_bytes_tls = 0;
    seen_route_cache_count_tls = 0;
    while (chunk) {
        SeenRouteChunk* next = chunk->older;
        // Parked chunks carry no budget charge: put it back so the ordinary
        // free path can take it off again.
        size_t bytes = chunk->bytes;
        if (seen_link_raw_recharge(bytes)) {
            seen_link_raw_free(chunk, bytes);
        } else {
            seen_link_raw_free(chunk, 0);
        }
        chunk = next;
    }
}

static void seen_route_cache_key_create(void) {
    if (pthread_key_create(&seen_route_cache_key, seen_route_cache_drop) != 0) {
        seen_link_fatal("region routing: cannot create the thread-exit key");
    }
}

// Park a released chunk. Returns 0 when the cache is full.
static int seen_route_cache_put(SeenRouteChunk* chunk) {
    if (seen_route_cache_count_tls >= SEEN_ROUTE_CACHE_MAX_CHUNKS ||
        seen_route_cache_bytes_tls + chunk->bytes > SEEN_ROUTE_CACHE_MAX_BYTES) return 0;
    if (!seen_route_cache_tls) {
        pthread_once(&seen_route_cache_key_once, seen_route_cache_key_create);
        pthread_setspecific(seen_route_cache_key, &seen_route_cache_tls);
    }
    seen_link_raw_uncharge(chunk->bytes);
    chunk->older = seen_route_cache_tls;
    seen_route_cache_tls = chunk;
    seen_route_cache_bytes_tls += chunk->bytes;
    seen_route_cache_count_tls++;
#if SEEN_ROUTE_CACHE_PURGE
    seen_route_cache_dirty_tls = 1;
#endif
    return 1;
}

// Parked chunks keep their address range but, once the thread has left its
// outermost region, not their physical pages: the payload past the chunk
// header page is handed back with MADV_DONTNEED. Nested regions reuse warm
// chunks; a program that finished its regions keeps no resident cache.
static void seen_route_cache_purge(void) {
#if SEEN_ROUTE_CACHE_PURGE
    if (!seen_route_cache_dirty_tls) return;
    seen_route_cache_dirty_tls = 0;
    static size_t page = 0;
    if (!page) {
        long ps = sysconf(_SC_PAGESIZE);
        page = ps > 0 ? (size_t)ps : 4096;
    }
    for (SeenRouteChunk* chunk = seen_route_cache_tls; chunk; chunk = chunk->older) {
        uintptr_t start = ((uintptr_t)(chunk + 1) + page - 1) & ~(uintptr_t)(page - 1);
        uintptr_t end = ((uintptr_t)chunk + chunk->bytes) & ~(uintptr_t)(page - 1);
        if (end > start) (void)madvise((void*)start, end - start, MADV_DONTNEED);
    }
#endif
}

// Take a parked chunk of at least `need` and at most 4 * `want` bytes.
static SeenRouteChunk* seen_route_cache_take(size_t need, size_t want) {
    SeenRouteChunk** link = &seen_route_cache_tls;
    for (SeenRouteChunk* chunk = *link; chunk; link = &chunk->older, chunk = *link) {
        if (chunk->bytes < need || chunk->bytes / 4 > want) continue;
        if (!seen_link_raw_recharge(chunk->bytes)) return NULL;
        *link = chunk->older;
        seen_route_cache_bytes_tls -= chunk->bytes;
        seen_route_cache_count_tls--;
        return chunk;
    }
    return NULL;
}
#else
static int seen_route_cache_put(SeenRouteChunk* chunk) { (void)chunk; return 0; }
static void seen_route_cache_purge(void) {}
static SeenRouteChunk* seen_route_cache_take(size_t need, size_t want) {
    (void)need; (void)want; return NULL;
}
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static int seen_route_add_chunk(SeenRouteRegion* region, size_t need) {
    size_t bytes = region->next_chunk_bytes;
    if (bytes < need) bytes = need;
    SeenRouteChunk* chunk = seen_route_cache_take(need, bytes);
    if (chunk) {
        bytes = chunk->bytes;
    } else {
        chunk = (SeenRouteChunk*)seen_link_raw_alloc(bytes);
        // Geometric growth is a performance preference, not the minimum
        // admission size. A small metadata request can still fit its budget
        // after large speculative buffers have exhausted the newest chunk.
        if (!chunk && bytes > need) {
            bytes = need;
            chunk = (SeenRouteChunk*)seen_link_raw_alloc(bytes);
        }
    }
    if (!chunk) return 0;
    chunk->older = region->chunk;
    chunk->bytes = bytes;
    chunk->begin = (char*)chunk + sizeof(SeenRouteChunk);
    chunk->cursor = chunk->begin;
    chunk->end = (char*)chunk + bytes;
    region->chunk = chunk;
    region->last_block = NULL;
    if (bytes >= region->next_chunk_bytes &&
        region->next_chunk_bytes < SEEN_ROUTE_MAX_CHUNK) region->next_chunk_bytes *= 2;
    seen_route_note_chunk(region, chunk);
    return 1;
}

// Bump-allocate `size` bytes from `region`, aligned to `alignment` (a power
// of two, at least 8). Blocks carry no header: the region accounts for its
// memory per chunk. Returns NULL only when a new chunk cannot be obtained
// (memory or budget exhausted) or the request is absurd.
static void* seen_route_alloc(SeenRouteRegion* region, int64_t size, int64_t alignment) {
    if (size <= 0) size = 1;
    if (SEEN_LINK_UNLIKELY(size > SEEN_ROUTE_MAX_REQUEST)) return NULL;
    if (alignment <= 0) alignment = 8;
    if (SEEN_LINK_UNLIKELY(!seen_route_valid_alignment(alignment))) return NULL;
    if (alignment < 8) alignment = 8;
    for (;;) {
        SeenRouteChunk* chunk = region->chunk;
        uintptr_t cursor = (uintptr_t)chunk->cursor;
        if (SEEN_LINK_UNLIKELY(cursor > UINTPTR_MAX - (uintptr_t)(alignment - 1))) return NULL;
        uintptr_t block = seen_route_align_up(cursor, (uintptr_t)alignment);
        if (SEEN_LINK_LIKELY(block <= (uintptr_t)chunk->end &&
            (uintptr_t)size <= (uintptr_t)chunk->end - block)) {
            chunk->cursor = (char*)block + size;
            region->last_block = (char*)block;
            region->used += size;
            return (void*)block;
        }
        size_t need = sizeof(SeenRouteChunk) + (size_t)alignment + (size_t)size;
        if (!seen_route_add_chunk(region, need)) return NULL;
    }
}

// The chunk of `region` holding `pointer`, or NULL.
static SeenRouteChunk* seen_route_chunk_of(SeenRouteRegion* region, const void* pointer) {
    for (SeenRouteChunk* chunk = region->chunk; chunk; chunk = chunk->older) {
        if ((const char*)pointer >= chunk->begin && (const char*)pointer < chunk->end) {
            return chunk;
        }
    }
    return NULL;
}

// Resize a region-owned block inside its own region ("allocation follows the
// owner"). The newest block grows or shrinks in place; any other block is
// copied to a new block and the old bytes stay until the region ends.
// `old_size` comes from the caller (the block has no header); the copy never
// reads past the chunk that holds `old`, whatever `old_size` says.
SEEN_LINK_RUNTIME_ONLY static void* seen_route_realloc(SeenRouteRegion* region, void* old,
    int64_t old_size, int64_t new_size, int64_t alignment) {
    if (new_size <= 0) new_size = 1;
    if (alignment < 8) alignment = 8;
    if (old_size < 0) old_size = 0;
    SeenRouteChunk* chunk = region->chunk;
    if ((char*)old == region->last_block &&
        ((uintptr_t)old & ((uintptr_t)alignment - 1)) == 0 &&
        new_size <= SEEN_ROUTE_MAX_REQUEST &&
        (uintptr_t)old + (uintptr_t)new_size <= (uintptr_t)chunk->end) {
        int64_t current = (int64_t)(chunk->cursor - (char*)old);
        chunk->cursor = (char*)old + new_size;
        region->used += new_size - current;
        return old;
    }
    SeenRouteChunk* home = seen_route_chunk_of(region, old);
    int64_t readable = home ? (int64_t)(home->end - (char*)old) : 0;
    void* block = seen_route_alloc(region, new_size, alignment);
    if (!block) return NULL;
    int64_t copy = old_size < new_size ? old_size : new_size;
    if (copy > readable) copy = readable;
    if (copy > 0) memcpy(block, old, (size_t)copy);
    return block;
}

static SeenRouteRegion* seen_route_require_live(void* handle, const char* operation) {
    SeenRouteRegion* region = (SeenRouteRegion*)handle;
    for (SeenRouteRegion* live = seen_route_live_tls; live; live = live->below) {
        if (live == region) {
            if (region->magic != SEEN_ROUTE_REGION_MAGIC) break;
            return region;
        }
    }
    fprintf(stderr,
        "Seen runtime error: %s: %p is not a live routed region of this thread\n",
        operation, handle);
    fflush(stderr);
    abort();
}

void* seen_region_scope_enter(int64_t initial_bytes, int64_t strategy) {
    size_t payload = initial_bytes > 0 ? (size_t)initial_bytes : SEEN_ROUTE_DEFAULT_BYTES;
    if (payload < SEEN_ROUTE_MIN_BYTES) payload = SEEN_ROUTE_MIN_BYTES;
    if (payload > SEEN_ROUTE_MAX_CHUNK) payload = SEEN_ROUTE_MAX_CHUNK;
    size_t bytes = seen_route_align_up(sizeof(SeenRouteRegion), 16) + payload;
    SeenRouteRegion* region = (SeenRouteRegion*)seen_link_raw_alloc(bytes);
    if (!region) seen_link_raw_oom("region scope", (int64_t)bytes);
    region->magic = SEEN_ROUTE_REGION_MAGIC;
    region->below = seen_route_live_tls;
    region->saved_target = seen_route_target_tls;
    region->chunk = &region->first;
    region->last_block = NULL;
    region->next_chunk_bytes = bytes * 2 < SEEN_ROUTE_MAX_CHUNK ? bytes * 2 : SEEN_ROUTE_MAX_CHUNK;
    region->low = UINTPTR_MAX;
    region->high = 0;
    region->used = 0;
    region->reserved = 0;
    region->strategy = strategy;
    region->value_finalizers = NULL;
    region->cleanup_buckets = NULL;
    region->cleanup_bucket_count = 0;
    region->cleanup_count = 0;
    region->inline_place_buckets = NULL;
    region->inline_place_bucket_count = 0;
    region->inline_place_count = 0;
    region->external_inline_count = 0;
    region->inline_place_free = NULL;
    region->first.older = NULL;
    region->first.bytes = bytes;
    region->first.begin = (char*)region + seen_route_align_up(sizeof(SeenRouteRegion), 16);
    region->first.cursor = region->first.begin;
    region->first.end = (char*)region + bytes;
    if (!seen_route_all_tls) {
        seen_route_low_tls = UINTPTR_MAX;
        seen_route_high_tls = 0;
    }
    region->all_older = seen_route_all_tls;
    region->all_newer = NULL;
    if (seen_route_all_tls) seen_route_all_tls->all_newer = region;
    seen_route_all_tls = region;
    seen_route_live_tls = region;
    seen_route_target_tls = region;
    seen_route_note_chunk(region, &region->first);
    return region;
}

/* Regional aliases do not destroy individual objects. Their owned fields,
 * including heap resources outside the region, are released exactly once
 * when the owning region ends. */
static size_t seen_route_cleanup_hash(const void* payload, size_t capacity) {
    uint64_t hash = (uint64_t)(uintptr_t)payload;
    hash ^= hash >> 33;
    hash *= UINT64_C(0xff51afd7ed558ccd);
    hash ^= hash >> 33;
    return (size_t)hash & (capacity - 1);
}

#ifdef SEEN_LINK_IN_RUNTIME
/* Queue each allocation only once, including while the queue is draining.
 * Keeping completed entries in the index turns regional graph destruction
 * into an iterative traversal: cycles and repeated aliases never recurse. */
static void seen_route_value_finalizer(SeenRouteRegion* region, void* payload,
    void (*destroy_fields)(int64_t)) {
    if (!payload || !destroy_fields) return;
    if (region->cleanup_bucket_count) {
        size_t bucket = seen_route_cleanup_hash(payload, region->cleanup_bucket_count);
        for (SeenRouteValueFinalizer* entry = region->cleanup_buckets[bucket];
             entry; entry = entry->next_hash) {
            if (entry->payload == payload) return;
        }
    }
    if (!region->cleanup_bucket_count ||
        region->cleanup_count >= region->cleanup_bucket_count - region->cleanup_bucket_count / 4) {
        size_t capacity = region->cleanup_bucket_count ? region->cleanup_bucket_count * 2 : 64;
        if (capacity < region->cleanup_bucket_count ||
            capacity > (size_t)INT64_MAX / sizeof(SeenRouteValueFinalizer*))
            seen_link_fatal("regional cleanup index overflow");
        SeenRouteValueFinalizer** buckets = seen_route_alloc(region,
            (int64_t)(capacity * sizeof(*buckets)), 8);
        if (!buckets) seen_link_raw_oom("regional cleanup index", capacity * sizeof(*buckets));
        memset(buckets, 0, capacity * sizeof(*buckets));
        for (size_t old = 0; old < region->cleanup_bucket_count; ++old) {
            SeenRouteValueFinalizer* entry = region->cleanup_buckets[old];
            while (entry) {
                SeenRouteValueFinalizer* next = entry->next_hash;
                size_t bucket = seen_route_cleanup_hash(entry->payload, capacity);
                entry->next_hash = buckets[bucket];
                buckets[bucket] = entry;
                entry = next;
            }
        }
        region->cleanup_buckets = buckets;
        region->cleanup_bucket_count = capacity;
    }
    SeenRouteValueFinalizer* finalizer = seen_route_alloc(region, sizeof(*finalizer), 8);
    if (!finalizer) seen_link_raw_oom("region value finalizer", sizeof(*finalizer));
    size_t bucket = seen_route_cleanup_hash(payload, region->cleanup_bucket_count);
    finalizer->payload = payload;
    finalizer->destroy_fields = destroy_fields;
    finalizer->next_hash = region->cleanup_buckets[bucket];
    region->cleanup_buckets[bucket] = finalizer;
    ++region->cleanup_count;
    /* Drain newest first (reverse queue order). Values with a user drop are
     * queued when they are constructed, so their destructors run in reverse
     * creation order (R5); a later owning drop finds the queued entry. */
    finalizer->older = region->value_finalizers;
    region->value_finalizers = finalizer;
}
#endif

void seen_region_scope_exit(void* handle) {
    SeenRouteRegion* region = (SeenRouteRegion*)handle;
    if (SEEN_LINK_UNLIKELY(!region || region != seen_route_live_tls ||
        region->magic != SEEN_ROUTE_REGION_MAGIC)) {
        fprintf(stderr,
            "Seen runtime error: seen_region_scope_exit: %p is not the innermost live routed region of this thread\n",
            handle);
        fflush(stderr);
        abort();
    }
    // Keep the region live while fields release regional aliases, but route
    // any incidental allocation to the outer target rather than this dying one.
    seen_route_target_tls = region->saved_target;
    SeenRouteRegion* saved_finalizing = seen_route_finalizing_tls;
    seen_route_finalizing_tls = region;
    while (region->value_finalizers) {
        SeenRouteValueFinalizer* finalizer = region->value_finalizers;
        region->value_finalizers = finalizer->older;
        if (finalizer->destroy_fields)
            finalizer->destroy_fields((int64_t)(intptr_t)finalizer->payload);
    }
    seen_route_finalizing_tls = saved_finalizing;
    seen_route_external_inline_count_tls -= region->external_inline_count;
    // Unlink first so the chunk frees below are ordinary heap frees.
    seen_route_live_tls = region->below;
    seen_route_target_tls = region->saved_target;
    if (region->all_newer) region->all_newer->all_older = region->all_older;
    else seen_route_all_tls = region->all_older;
    if (region->all_older) region->all_older->all_newer = region->all_newer;
    seen_route_refresh_bounds();
    region->magic = 0;
    SeenRouteChunk* chunk = region->chunk;
    while (chunk && chunk != &region->first) {
        SeenRouteChunk* older = chunk->older;
        if (!seen_route_cache_put(chunk)) seen_link_raw_free(chunk, chunk->bytes);
        chunk = older;
    }
    seen_link_raw_free(region, region->first.bytes);
    if (!seen_route_live_tls) seen_route_cache_purge();
}

int64_t seen_region_outside_begin(void) {
    SeenRouteRegion* target = seen_route_target_tls;
    if (target) seen_route_target_tls = target->below;
    return (int64_t)(intptr_t)target;
}

void seen_region_outside_end(int64_t token) {
    if (token == 0) {
        seen_route_target_tls = NULL;
        return;
    }
    seen_route_target_tls = seen_route_require_live((void*)(intptr_t)token,
        "seen_region_outside_end");
}

int64_t seen_region_scope_mark(void) {
    return (int64_t)(intptr_t)seen_route_live_tls;
}

int64_t seen_region_route_target(void) {
    return (int64_t)(intptr_t)seen_route_target_tls;
}

void seen_region_scope_unwind(int64_t mark, int64_t target) {
    SeenRouteRegion* stop = (SeenRouteRegion*)(intptr_t)mark;
    if (stop) (void)seen_route_require_live(stop, "seen_region_scope_unwind");
    while (seen_route_live_tls != stop) {
        seen_region_scope_exit(seen_route_live_tls);
    }
    seen_region_outside_end(target);
}

void* seen_region_scope_alloc(void* handle, int64_t size, int64_t alignment) {
    SeenRouteRegion* region = (SeenRouteRegion*)handle;
    if (SEEN_LINK_UNLIKELY(!region || region->magic != SEEN_ROUTE_REGION_MAGIC)) {
        (void)seen_route_require_live(handle, "seen_region_scope_alloc");
    }
    if (alignment <= 0) alignment = 16;
    if (SEEN_LINK_UNLIKELY(!seen_route_valid_alignment(alignment))) {
        seen_link_fatal("seen_region_scope_alloc: alignment must be a power of two up to 65536");
    }
    void* block = seen_route_alloc(region, size, alignment);
    if (!block) seen_link_raw_oom("region scope allocation", size);
    return block;
}

int64_t seen_region_owns(void* pointer) {
    return seen_route_owner(pointer) != NULL ? 1 : 0;
}

static SeenRouteInlinePlace* seen_region_inline_find(SeenRouteRegion* region,
    const void* address, void (*cleanup)(int64_t)) {
    if (!region->inline_place_bucket_count) return NULL;
    size_t bucket = seen_route_cleanup_hash(address, region->inline_place_bucket_count);
    for (SeenRouteInlinePlace* place = region->inline_place_buckets[bucket];
         place; place = place->next) {
        if (place->address == address && place->cleanup == cleanup) return place;
    }
    return NULL;
}

/* Outside allocations can carry a partially destroyed field owned by a
 * regional root. Reuse the same typed records, never the lexical allocation
 * target. Ordinary regional places keep the direct region lookup. */
static SeenRouteRegion* seen_region_inline_record_owner(void* address,
    void (*cleanup)(int64_t)) {
    SeenRouteRegion* region = seen_route_owner(address);
    if (!seen_route_external_inline_count_tls) return region;
    SeenRouteRegion* found = region && seen_region_inline_find(region, address, cleanup)
        ? region : NULL;
    for (SeenRouteRegion* candidate = seen_route_all_tls; candidate;
         candidate = candidate->all_older) {
        if (!candidate->external_inline_count || candidate == found) continue;
        if (!seen_region_inline_find(candidate, address, cleanup)) continue;
        if (found) seen_link_fatal("ambiguous regional inline owner");
        found = candidate;
    }
    return found ? found : region;
}

int64_t seen_region_inline_live(void* address, void (*cleanup)(int64_t)) {
    if (!address || !cleanup) seen_link_fatal("invalid regional inline place identity");
    SeenRouteRegion* region = seen_region_inline_record_owner(address, cleanup);
    if (!region) return 1;
    SeenRouteInlinePlace* place = seen_region_inline_find(region, address, cleanup);
    return place ? place->live : 1;
}

/* Called on the logical release of every outside allocation route, including
 * retained pool/Link slots. Only exceptional external partial-place records
 * need an allocation-identity scan; the normal release has a single zero-count guard. Rows
 * are recycled in their actual owner's region, bounding reuse by peak live
 * partial places rather than the number of allocation/release cycles. */
void seen_region_inline_forget_allocation(void* allocation, int64_t bytes) {
    if (!seen_route_external_inline_count_tls || !allocation) return;
    (void)bytes; // exact allocation identity, never an inferred extent
    for (SeenRouteRegion* region = seen_route_all_tls; region;
         region = region->all_older) {
        if (!region->external_inline_count) continue;
        for (size_t bucket = 0; bucket < region->inline_place_bucket_count; ++bucket) {
            SeenRouteInlinePlace** cursor = &region->inline_place_buckets[bucket];
            while (*cursor) {
                SeenRouteInlinePlace* place = *cursor;
                if (!place->external || place->allocation != allocation) {
                    cursor = &place->next;
                    continue;
                }
                *cursor = place->next;
                place->next = region->inline_place_free;
                region->inline_place_free = place;
                --region->inline_place_count;
                --region->external_inline_count;
                --seen_route_external_inline_count_tls;
            }
        }
    }
}

/* Immediate ownership transfers destroy remaining values now, while their
 * region retains storage. Normal region finalizers need only query validity;
 * they do not allocate a tombstone for every ordinary object. */
int64_t seen_region_inline_begin_cleanup(void* address,
    void (*cleanup)(int64_t)) {
    if (!seen_region_inline_live(address, cleanup)) return 0;
    SeenRouteRegion* region = seen_region_inline_record_owner(address, cleanup);
    if (seen_route_immediate_cleanup_depth_tls ||
        (region && region == seen_route_chain_cleanup_tls)) {
        seen_region_inline_set_live(address, cleanup, 0);
#ifdef SEEN_LINK_IN_RUNTIME
        /* A child may already have an R2 queue entry. Consuming it here
         * prevents its later callback from entering the same body twice. */
        if (region && region->cleanup_bucket_count) {
            size_t bucket = seen_route_cleanup_hash(address, region->cleanup_bucket_count);
            for (SeenRouteValueFinalizer* entry = region->cleanup_buckets[bucket];
                 entry; entry = entry->next_hash) {
                if (entry->payload == address) { entry->destroy_fields = NULL; break; }
            }
        }
#endif
    }
    return 1;
}

void seen_region_drop_now(int64_t payload, void (*cleanup)(int64_t)) {
    if (!payload || !cleanup) return;
    if (seen_route_immediate_cleanup_depth_tls == UINT32_MAX)
        seen_link_fatal("immediate regional cleanup nesting overflow");
    ++seen_route_immediate_cleanup_depth_tls;
    cleanup(payload);
    --seen_route_immediate_cleanup_depth_tls;
}

void seen_region_inline_set_live_for_owner(void* owner, void* allocation,
    void* address, void (*cleanup)(int64_t), int64_t live) {
    if (!address || !cleanup || (live != 0 && live != 1))
        seen_link_fatal("invalid regional inline place validity");
    SeenRouteRegion* owner_region = seen_route_owner(owner);
    SeenRouteRegion* storage_region = allocation ? seen_route_owner(allocation)
        : seen_route_owner(address);
    SeenRouteRegion* region = storage_region;
    if (!region) {
        SeenRouteRegion* previous = seen_region_inline_record_owner(address, cleanup);
        SeenRouteInlinePlace* old = previous ? seen_region_inline_find(previous, address, cleanup) : NULL;
        if (old && (!allocation || old->allocation == allocation)) region = previous;
        else region = owner_region;
    }
    if (!region) return;
    if (!storage_region && owner_region && region != owner_region)
        seen_link_fatal("regional inline owner changed without allocation release");
    SeenRouteInlinePlace* found = seen_region_inline_find(region, address, cleanup);
    if (found) {
        if (allocation && found->external && found->allocation != allocation)
            seen_link_fatal("ambiguous regional inline allocation identity");
        found->live = live;
        return;
    }
    if (!storage_region && !allocation)
        seen_link_fatal("outside inline place requires actual allocation identity");
    // Fresh/reinitialized storage is valid by default; do not allocate records
    // for objects that never have fields moved out of them.
    if (live) return;
    if (!region->inline_place_bucket_count || region->inline_place_count >=
        region->inline_place_bucket_count - region->inline_place_bucket_count / 4) {
        size_t capacity = region->inline_place_bucket_count ?
            region->inline_place_bucket_count * 2 : 64;
        if (capacity < region->inline_place_bucket_count ||
            capacity > (size_t)INT64_MAX / sizeof(SeenRouteInlinePlace*))
            seen_link_fatal("regional inline place index overflow");
        SeenRouteInlinePlace** buckets = seen_route_alloc(region,
            (int64_t)(capacity * sizeof(*buckets)), 8);
        if (!buckets) seen_link_raw_oom("regional inline place index", capacity * sizeof(*buckets));
        memset(buckets, 0, capacity * sizeof(*buckets));
        for (size_t old = 0; old < region->inline_place_bucket_count; ++old) {
            SeenRouteInlinePlace* place = region->inline_place_buckets[old];
            while (place) {
                SeenRouteInlinePlace* next = place->next;
                size_t bucket = seen_route_cleanup_hash(place->address, capacity);
                place->next = buckets[bucket];
                buckets[bucket] = place;
                place = next;
            }
        }
        region->inline_place_buckets = buckets;
        region->inline_place_bucket_count = capacity;
    }
    SeenRouteInlinePlace* place = region->inline_place_free;
    if (place) region->inline_place_free = place->next;
    else place = seen_route_alloc(region, sizeof(*place), 8);
    if (!place) seen_link_raw_oom("regional inline place", sizeof(*place));
    size_t bucket = seen_route_cleanup_hash(address, region->inline_place_bucket_count);
    place->address = address;
    place->allocation = allocation;
    place->cleanup = cleanup;
    place->live = live;
    place->external = !storage_region || seen_route_owner(address) != region;
    if (place->external) {
        ++region->external_inline_count;
        ++seen_route_external_inline_count_tls;
    }
    place->next = region->inline_place_buckets[bucket];
    region->inline_place_buckets[bucket] = place;
    ++region->inline_place_count;
}

void seen_region_inline_set_live(void* address, void (*cleanup)(int64_t),
    int64_t live) {
    seen_region_inline_set_live_for_owner(NULL, NULL, address, cleanup, live);
}

int64_t seen_region_scope_depth(void) {
    int64_t depth = 0;
    for (SeenRouteRegion* region = seen_route_live_tls; region; region = region->below) depth++;
    return depth;
}

int64_t seen_region_scope_used(void* handle) {
    return seen_route_require_live(handle, "seen_region_scope_used")->used;
}

int64_t seen_region_scope_reserved(void* handle) {
    return seen_route_require_live(handle, "seen_region_scope_reserved")->reserved;
}

#ifndef SEEN_LINK_IN_RUNTIME
// Stand-alone build: no memory budget. seen_runtime.c provides the budgeted
// definition.
void seen_checked_free(void* pointer, int64_t size) {
    (void)size;
    if (!pointer || seen_route_owner(pointer)) return;
    seen_region_inline_forget_allocation(pointer, size);
    free(pointer);
}
#endif
