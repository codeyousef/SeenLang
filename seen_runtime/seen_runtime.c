// Seen Runtime Library Implementation
// Provides C implementations of Seen standard library functions

#ifdef _WIN32
// ============================================================================
// Windows (mingw-w64) build — pull in compatibility layer
// ============================================================================
#include "seen_runtime.h"
#include "seen_compat_win32.h"
#include <errno.h>
#include <float.h>
#include <sys/stat.h>
#include <math.h>
#include <time.h>
#include <wchar.h>

// On Windows, seen_aligned_realloc must use _aligned_realloc/_aligned_free
// instead of allocating new + memcpy + free (which would crash with _aligned_malloc memory).
#define SEEN_WIN32_ALIGNED 1

#else // !_WIN32
// ============================================================================
// POSIX build (Linux, macOS, etc.)
// ============================================================================
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "seen_runtime.h"
#include <errno.h>
#include <float.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <dirent.h>
#include <sys/statvfs.h>
#include <sys/file.h>
#if defined(__linux__)
#include <sys/random.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <linux/fs.h>
#endif
#if !defined(__ANDROID__)
#include <execinfo.h>
#endif
#include <math.h>
#include <time.h>
#include <sched.h>
#include <pthread.h>
#include <spawn.h>
#include <dlfcn.h>
#include <sys/mman.h>

// Apple platform headers
#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <mach-o/dyld.h>
#endif

// Apple/Android aligned_alloc compatibility shim.
// Some POSIX toolchains either lack aligned_alloc or require stricter C11
// feature availability than the runtime build currently uses.
#if defined(__APPLE__) || defined(__ANDROID__)
#include <stdlib.h>
static inline void* seen_aligned_alloc(size_t alignment, size_t size) {
    void* ptr = NULL;
    // Round size up to a multiple of alignment
    size_t aligned_size = ((size + alignment - 1) / alignment) * alignment;
    if (aligned_size == 0) aligned_size = alignment;
    if (posix_memalign(&ptr, alignment, aligned_size) != 0)
        return NULL;
    return ptr;
}
#define aligned_alloc(a, s) seen_aligned_alloc(a, s)
#endif

// On POSIX, aligned memory can be freed with regular free()
#define seen_aligned_free(p) free(p)

#endif // _WIN32

#if defined(_MSC_VER) && !defined(__clang__)
#define SEEN_WEAK
#else
#define SEEN_WEAK __attribute__((weak))
#endif

#include <ctype.h>

#include "reactor_abi.c"
#include "sync_abi.c"
#include "src/executor_abi.c"
#include "src/executor_socket_abi.c"
#include "src/executor_completion_abi.c"
#include "src/io_uring_abi.c"
#include "src/iocp_abi.c"
#include "src/macos_io_abi.c"
#include "src/executor_readiness_abi.c"
#include "src/executor_process_abi.c"
#include "src/executor_stream_abi.c"

/* Allocation and reservation form one transaction across worker threads.
 * Nested allocator helpers reuse the owning thread's guard. In particular,
 * a slab allocation may reserve physical memory without deadlocking itself.
 * The cleanup guard releases on every early return. */
static atomic_bool seen_allocator_guard;
static _Thread_local unsigned int seen_allocator_depth;

/* glibc publishes whether the process has ever had a second thread. While it
 * has not, nothing can hold or contend the guard, so taking it needs no
 * locked instruction; it is still marked held, so a thread created inside a
 * transaction waits like any other. */
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 32)
#include <sys/single_threaded.h>
#define SEEN_PROCESS_SINGLE_THREADED() (__libc_single_threaded)
#endif
#endif
#ifndef SEEN_PROCESS_SINGLE_THREADED
#define SEEN_PROCESS_SINGLE_THREADED() 0
#endif

__attribute__((cold, noinline))
static void seen_allocator_enter_contended(void) {
    while (atomic_exchange_explicit(&seen_allocator_guard, true,
                                    memory_order_acquire)) {
#if defined(_WIN32)
        SwitchToThread();
#else
        sched_yield();
#endif
    }
}

static inline void seen_allocator_enter(void) {
    if (seen_allocator_depth++ != 0) return;
    if (__builtin_expect(SEEN_PROCESS_SINGLE_THREADED() != 0, 1)) {
        atomic_store_explicit(&seen_allocator_guard, true, memory_order_relaxed);
        return;
    }
    if (__builtin_expect(atomic_exchange_explicit(&seen_allocator_guard, true,
                                                  memory_order_acquire), 0)) {
        seen_allocator_enter_contended();
    }
}

static inline void seen_allocator_leave(void) {
    if (--seen_allocator_depth == 0)
        atomic_store_explicit(&seen_allocator_guard, false, memory_order_release);
}

static void seen_allocator_fork_enter(void) { seen_allocator_enter(); }
static void seen_allocator_fork_leave(void) { seen_allocator_leave(); }

static void seen_allocator_scope_leave(int *active) {
    if (*active) seen_allocator_leave();
}

#define SEEN_ALLOCATOR_SCOPE() \
    int seen_allocator_scope __attribute__((cleanup(seen_allocator_scope_leave))) \
        = (seen_allocator_enter(), 1)

#if !defined(_WIN32)
static pthread_once_t seen_allocator_fork_once = PTHREAD_ONCE_INIT;
static void seen_allocator_register_fork_handlers(void) {
    if (pthread_atfork(seen_allocator_fork_enter, seen_allocator_fork_leave,
                       seen_allocator_fork_leave) != 0) {
        fputs("Seen runtime cannot install allocator fork guards\n", stderr);
        abort();
    }
}
#endif
#include "src/arm_vector_abi.c"
/* Link allocator and region routing. Included before the allocation observer
 * because the observed free consults the routing state. */
#define SEEN_LINK_IN_RUNTIME 1
#include "seen_link.c"
#include "src/allocation_observer_abi.c"

static inline size_t seen_align_up(size_t n, size_t align);
static void seen_oom_abort(const char* context, int64_t size);

// ============================================================================
// Pool Allocator - size-class slab allocator
//
// Objects of up to 256 bytes come from 1 MiB slabs, one size class per slab,
// with no per-object header. Slabs are aligned to their size and registered in
// a two-level table, so the slab of any pointer is found with two loads
// instead of a walk over every slab. Each slab keeps its own free list and
// live count. When the last object of a slab is released, the slab stays if it
// is its class's only slab with room, else it goes to a small cache of whole
// slabs, and beyond that back to the operating system.
// ============================================================================

// Size classes: every 8 bytes up to 80, every 16 up to 128, every 32 up to 256.
#define POOL_NUM_CLASSES 17
// Classes past the size classes hold runtime objects that own further storage
// (the four HashMap header kinds). Compiled code releases such a header with
// seen_pool_free like any class instance; its slab tells the pool what else
// has to be released with it.
#define POOL_OWNER_CLASSES 4
#define POOL_TOTAL_CLASSES (POOL_NUM_CLASSES + POOL_OWNER_CLASSES)
#define POOL_OWNER_SLOT 48
#define POOL_SLAB_SHIFT 20
#define POOL_SLAB_SIZE (1 << POOL_SLAB_SHIFT) // 1MB slabs
#define POOL_MAX_SIZE 256
// A slab is sized against the remaining budget as one of this many shares.
#define POOL_BUDGET_SHARES 20
#define POOL_SLAB_HEADER 64      // keeps 16-byte slot alignment
#define POOL_EMPTY_CACHE_MAX 2   // fully free slabs kept to avoid map/unmap thrash
#define POOL_ADDRESS_BITS 48
#define POOL_LEAF_BITS 14
#define POOL_ROOT_BITS (POOL_ADDRESS_BITS - POOL_SLAB_SHIFT - POOL_LEAF_BITS)

typedef struct PoolSlab {
    void *free;            // released slots of this slab
    uint32_t used;         // bump offset from the slab start
    uint32_t capacity;     // usable bytes from the slab start
    uint32_t live;         // checked-out slots
    uint16_t cls;
    uint16_t listed;       // 1 while on its class's list of slabs with room
    uint32_t slot;         // slot size in bytes
    uint32_t reciprocal;   // ceil(2^32 / slot)
    uint32_t span;         // request sizes slot - span + 1 .. slot use this class
    struct PoolSlab *next;
    struct PoolSlab *prev;
    uint32_t trim_live;    // live count at the last sparse trim (0: none)
} PoolSlab;

_Static_assert(sizeof(PoolSlab) <= POOL_SLAB_HEADER, "pool slab header size");
/* Slots start POOL_SLAB_HEADER bytes into a slab aligned to its size and are
 * packed at the slot size, so every class whose slot size is a multiple of 16
 * hands out 16-byte-aligned slots. A request of 16k bytes always maps to such
 * a class; classes with vector fields rely on it. */
_Static_assert(POOL_SLAB_HEADER % 16 == 0, "pool slots keep 16-byte alignment");

// Slabs with at least one available slot, per class. A full slab is unlinked
// and comes back to the head of its list on the first release into it.
static PoolSlab *pool_available[POOL_TOTAL_CLASSES];
static PoolSlab *pool_empty_cache[POOL_EMPTY_CACHE_MAX];
static int pool_empty_cached = 0;
// Address -> slab. The root covers 48 address bits; a leaf (128 KiB of
// pointers, touched only where slabs live) covers 16 GiB.
static PoolSlab **pool_slab_root[1 << POOL_ROOT_BITS];
// Physical slab capacity remains charged against the allocation budget, but
// only checked-out slots are live user allocations. Both counters and the
// slab lists are protected by the same reentrant allocator transaction.
static int64_t pool_committed_bytes = 0;
static int64_t pool_live_bytes = 0;

static const uint16_t pool_class_slots[POOL_NUM_CLASSES] = {
    8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 96, 112, 128, 160, 192, 224, 256
};

/* Class of a request of 1..POOL_MAX_SIZE bytes. */
static inline unsigned pool_size_class(uint64_t size) {
    if (__builtin_expect(size <= 80, 1)) return (unsigned)(size - 1) >> 3;
    if (size <= 128) return 10 + ((unsigned)(size - 81) >> 4);
    return 13 + ((unsigned)(size - 129) >> 5);
}

static inline uint32_t pool_class_slot(unsigned cls) {
    return cls < POOL_NUM_CLASSES ? pool_class_slots[cls] : POOL_OWNER_SLOT;
}

static void seen_pool_release_owner(void *object, unsigned kind);

static inline PoolSlab *pool_slab_of(const void *pointer) {
    uint64_t address = (uint64_t)(uintptr_t)pointer;
    if (__builtin_expect((address >> POOL_ADDRESS_BITS) != 0, 0)) return NULL;
    PoolSlab **leaf =
        pool_slab_root[address >> (POOL_SLAB_SHIFT + POOL_LEAF_BITS)];
    if (__builtin_expect(leaf == NULL, 0)) return NULL;
    return leaf[(address >> POOL_SLAB_SHIFT) & ((1u << POOL_LEAF_BITS) - 1)];
}

/* The live region of this thread that owns `pointer`, or NULL. Region chunks
 * come from the raw heap and never from pool slabs, so an address the slab
 * table knows is answered without walking the thread's region chunks. Values
 * built with a lifetime independent of the region (Copy objects created
 * inside it) and ordinary pool objects released inside a region take this
 * path on every release. */
static inline SeenRouteRegion *seen_route_owner_unpooled(const void *pointer) {
    if (__builtin_expect(seen_route_all_tls == NULL, 1)) return NULL;
    if (pool_slab_of(pointer) != NULL) return NULL;
    return seen_route_owner_slow(pointer);
}

static int pool_slab_register(void *base, PoolSlab *slab) {
    uint64_t address = (uint64_t)(uintptr_t)base;
    if ((address >> POOL_ADDRESS_BITS) != 0) return 0;
    size_t root = (size_t)(address >> (POOL_SLAB_SHIFT + POOL_LEAF_BITS));
    PoolSlab **leaf = pool_slab_root[root];
    if (!leaf) {
        if (!slab) return 1;
        /* Allocator metadata: not charged to the program's budget. */
        leaf = (PoolSlab **)calloc((size_t)1 << POOL_LEAF_BITS,
                                   sizeof(PoolSlab *));
        if (!leaf) return 0;
        pool_slab_root[root] = leaf;
    }
    leaf[(address >> POOL_SLAB_SHIFT) & ((1u << POOL_LEAF_BITS) - 1)] = slab;
    return 1;
}

/* One slab-aligned, slab-sized block straight from the operating system, so
 * that releasing it really lowers the resident set. */
static void *pool_os_map(void) {
#if defined(_WIN32)
    return _aligned_malloc(POOL_SLAB_SIZE, POOL_SLAB_SIZE);
#else
    const uintptr_t mask = (uintptr_t)POOL_SLAB_SIZE - 1;
    /* Consecutive anonymous mappings are usually adjacent, so after the
       first slab an exact-size request tends to come back aligned. */
    void *exact = mmap(NULL, POOL_SLAB_SIZE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (exact == MAP_FAILED) return NULL;
    if (((uintptr_t)exact & mask) == 0) return exact;
    munmap(exact, POOL_SLAB_SIZE);
    size_t span = (size_t)POOL_SLAB_SIZE * 2;
    char *raw = (char *)mmap(NULL, span, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uintptr_t aligned = ((uintptr_t)raw + mask) & ~mask;
    size_t head = (size_t)(aligned - (uintptr_t)raw);
    size_t tail = span - head - POOL_SLAB_SIZE;
    if (head) munmap(raw, head);
    if (tail) munmap((char *)aligned + POOL_SLAB_SIZE, tail);
    return (void *)aligned;
#endif
}

static void pool_os_unmap(void *base) {
#if defined(_WIN32)
    _aligned_free(base);
#else
    munmap(base, POOL_SLAB_SIZE);
#endif
}

static size_t seen_pool_slab_capacity(size_t slot) {
    int64_t remaining = seen_memory_remaining_bytes();
    size_t capacity = POOL_SLAB_SIZE;
    /* Preserve headroom for other size classes and diagnostics. A small
       request must not require a full megabyte of unneeded slab reserve. */
    if (remaining < (int64_t)POOL_SLAB_SIZE * POOL_BUDGET_SHARES) {
        capacity = remaining > 0 ? (size_t)remaining / POOL_BUDGET_SHARES : 0;
        if (capacity > POOL_SLAB_SIZE) capacity = POOL_SLAB_SIZE;
        size_t slots = capacity > POOL_SLAB_HEADER ?
            (capacity - POOL_SLAB_HEADER) / slot : 0;
        if (slots == 0) slots = 1;
        capacity = POOL_SLAB_HEADER + slots * slot;
    }
    return capacity;
}

static inline void pool_list_push(PoolSlab *slab) {
    PoolSlab *head = pool_available[slab->cls];
    slab->prev = NULL;
    slab->next = head;
    if (head) head->prev = slab;
    pool_available[slab->cls] = slab;
    slab->listed = 1;
}

/* A full slab that a release gave room again. It goes behind the head, not
 * in front: allocation keeps draining the slab it is working on instead of
 * taking this slab's one free slot, finding it full again and unlinking it
 * on the next round (which also made the listed test unpredictable under
 * random churn; 0.24 WP-6). */
static inline void pool_list_requeue(PoolSlab *slab) {
    PoolSlab *head = pool_available[slab->cls];
    if (!head) {
        pool_list_push(slab);
        return;
    }
    slab->prev = head;
    slab->next = head->next;
    if (head->next) head->next->prev = slab;
    head->next = slab;
    slab->listed = 1;
}

static inline void pool_list_remove(PoolSlab *slab) {
    if (slab->prev) slab->prev->next = slab->next;
    else pool_available[slab->cls] = slab->next;
    if (slab->next) slab->next->prev = slab->prev;
    slab->next = NULL;
    slab->prev = NULL;
    slab->listed = 0;
}

/* AddressSanitizer cannot see slots recycled inside a slab. In ASan builds a
 * released slot is poisoned (all but its free-list link) and unpoisoned when
 * handed out again, so use-after-free of pool memory is reported.
 * LeakSanitizer scans only its own heap chunks, stacks, globals and TLS, not
 * the anonymous mappings slabs come from: a heap buffer owned by a live pool
 * object (an Array field of a class held by a global) would be reported as a
 * leak. Every slab is therefore a root region while it is mapped, and a
 * released slot is cleared (past its link) before it is poisoned, so only
 * live slots keep heap buffers reachable. */
#if defined(__SANITIZE_ADDRESS__)
#define SEEN_POOL_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SEEN_POOL_ASAN 1
#endif
#endif
#ifdef SEEN_POOL_ASAN
#include <sanitizer/asan_interface.h>
#include <sanitizer/lsan_interface.h>
#define SEEN_POOL_UNPOISON(p, n) ASAN_UNPOISON_MEMORY_REGION((p), (n))
#define SEEN_POOL_POISON_RELEASED(p, n) do { \
        memset((char *)(p) + sizeof(void *), 0, (size_t)(n) - sizeof(void *)); \
        ASAN_POISON_MEMORY_REGION((p), (n)); \
    } while (0)
#define SEEN_POOL_LSAN_ROOT(slab) \
    __lsan_register_root_region((slab), POOL_SLAB_SIZE)
#define SEEN_POOL_LSAN_UNROOT(slab) \
    __lsan_unregister_root_region((slab), POOL_SLAB_SIZE)
/* The free-list link lives in the released slot; only the allocator reads it. */
static inline void *seen_pool_read_link(void *slot) {
    ASAN_UNPOISON_MEMORY_REGION(slot, sizeof(void *));
    void *next = *(void **)slot;
    ASAN_POISON_MEMORY_REGION(slot, sizeof(void *));
    return next;
}
#else
#define SEEN_POOL_UNPOISON(p, n) ((void)0)
#define SEEN_POOL_POISON_RELEASED(p, n) ((void)0)
#define SEEN_POOL_LSAN_ROOT(slab) ((void)0)
#define SEEN_POOL_LSAN_UNROOT(slab) ((void)0)
#define seen_pool_read_link(slot) (*(void **)(slot))
#endif

/* Returning memory after a burst. An empty slab keeps its address range,
 * registration and budget charge, but its dirty payload pages go back to the
 * operating system (page 0 holds the header and stays). Purging is not done on
 * every emptying: allocate/release churn would fault the same pages back in.
 * It runs only when the pool as a whole is mostly idle -- live slots under
 * 1/8 of committed slab bytes and at least POOL_TRIM_MIN_IDLE idle bytes --
 * which is the state right after a large structure was released. ASan builds
 * keep their poisoned pages untouched. */
#define POOL_TRIM_MIN_IDLE ((int64_t)1 << 20)
/* Emptying a sole slab used past this takes the cold path, where a trim may
 * run; smaller ping-pong stays on the fast path. */
#define POOL_TRIM_SOLE_SLAB_USED 65536
#if !defined(SEEN_POOL_ASAN) && defined(__linux__) && defined(MADV_DONTNEED)
static size_t pool_page_size(void) {
    static size_t page_size = 0;
    if (!page_size) {
        long ps = sysconf(_SC_PAGESIZE);
        page_size = ps > 0 && (size_t)ps <= POOL_SLAB_SIZE
            ? (size_t)ps : 4096;
    }
    return page_size;
}
#endif

static void pool_slab_purge_pages(PoolSlab *slab) {
#if !defined(SEEN_POOL_ASAN) && defined(__linux__) && defined(MADV_DONTNEED)
    size_t page_size = pool_page_size();
    size_t end = ((size_t)slab->used + page_size - 1) & ~(page_size - 1);
    if (end > slab->capacity) end = slab->capacity & ~(page_size - 1);
    if (end > page_size)
        (void)madvise((char *)slab + page_size, end - page_size, MADV_DONTNEED);
#endif
    /* Empty either way: the next allocation bump-starts on clean pages. */
    slab->free = NULL;
    slab->used = POOL_SLAB_HEADER;
    slab->trim_live = 0;
}

/* A slab that still holds a few live slots: purge the pages that hold none.
 * Free slots on purged pages leave the free list (writing their links would
 * fault the pages back in); they come back when the slab empties and restarts
 * from its header. Runs again on a slab only after half of the live slots it
 * kept have gone, so a release storm scans each slab a bounded number of
 * times. */
static void pool_slab_purge_sparse(PoolSlab *slab) {
#if !defined(SEEN_POOL_ASAN) && defined(__linux__) && defined(MADV_DONTNEED)
    uint32_t slot = slab->slot;
    uint32_t live = slab->live;
    if (slab->trim_live != 0 && live * 2 > slab->trim_live) return;
    uint64_t span_bytes = (uint64_t)slab->used - POOL_SLAB_HEADER;
    if ((uint64_t)live * slot * 4 > span_bytes) return;
    size_t page_size = pool_page_size();
    uint32_t slots = (uint32_t)(span_bytes / slot);
    size_t words = ((size_t)slots + 63) / 64;
    /* Allocator metadata, released before returning. */
    uint64_t *free_bits = (uint64_t *)calloc(words, sizeof(uint64_t));
    if (!free_bits) return;
    for (void *p = slab->free; p; p = *(void **)p) {
        uint32_t index = (uint32_t)(((uintptr_t)p - (uintptr_t)slab -
            POOL_SLAB_HEADER) / slot);
        free_bits[index >> 6] |= (uint64_t)1 << (index & 63);
    }
    /* A page is purgeable when every slot touching it is free. */
    size_t pages = ((size_t)slab->used + page_size - 1) / page_size;
    uint8_t *purge = (uint8_t *)calloc(pages, 1);
    if (!purge) { free(free_bits); return; }
    for (size_t page = 1; page < pages; page++) {
        uintptr_t start = page * page_size, end = start + page_size;
        if (end > slab->used) end = slab->used;
        if (start < POOL_SLAB_HEADER) continue;
        uint32_t first = (uint32_t)((start - POOL_SLAB_HEADER) / slot);
        uint32_t last = (uint32_t)((end - 1 - POOL_SLAB_HEADER) / slot);
        int all_free = 1;
        for (uint32_t i = first; i <= last && i < slots; i++) {
            if (!(free_bits[i >> 6] & ((uint64_t)1 << (i & 63)))) { all_free = 0; break; }
        }
        /* Only whole pages below `used` go; the partial tail page keeps the
           bump region's first slot intact. */
        purge[page] = (uint8_t)(all_free && end - start == page_size);
    }
    /* Rebuild the free list from slots off purged pages, lowest first. */
    void *head = NULL;
    void **link = &head;
    for (uint32_t i = 0; i < slots; i++) {
        if (!(free_bits[i >> 6] & ((uint64_t)1 << (i & 63)))) continue;
        uintptr_t off = POOL_SLAB_HEADER + (uintptr_t)i * slot;
        size_t pa = off / page_size, pb = (off + slot - 1) / page_size;
        if (purge[pa] || (pb < pages && purge[pb])) continue;
        void *p = (char *)slab + off;
        *link = p;
        link = (void **)p;
    }
    *link = NULL;
    slab->free = head;
    size_t page = 1;
    while (page < pages) {
        if (!purge[page]) { page++; continue; }
        size_t run = page;
        while (run < pages && purge[run]) run++;
        (void)madvise((char *)slab + page * page_size,
                      (run - page) * page_size, MADV_DONTNEED);
        page = run;
    }
    slab->trim_live = live ? live : 1;
    free(purge);
    free(free_bits);
#else
    (void)slab;
#endif
}

static void pool_slab_release(PoolSlab *slab) {
    size_t capacity = slab->capacity;
    SEEN_POOL_UNPOISON(slab, capacity);
    (void)pool_slab_register(slab, NULL);
    SEEN_POOL_LSAN_UNROOT(slab);
    pool_os_unmap(slab);
    pool_committed_bytes -= (int64_t)capacity;
    seen_memory_release_bytes((int64_t)capacity);
}

/* A slab with room for class `cls`, linked at the head of its list. */
__attribute__((cold, noinline))
static PoolSlab *pool_slab_acquire(unsigned cls) {
    size_t slot = pool_class_slot(cls);
    PoolSlab *slab = NULL;
    if (pool_empty_cached > 0) {
        slab = pool_empty_cache[--pool_empty_cached];
    } else {
        size_t capacity = seen_pool_slab_capacity(slot);
        if (!seen_memory_try_reserve_bytes((int64_t)capacity)) return NULL;
        slab = (PoolSlab *)pool_os_map();
        if (slab && !pool_slab_register(slab, slab)) {
            pool_os_unmap(slab);
            slab = NULL;
        }
        if (!slab) {
            seen_memory_release_bytes((int64_t)capacity);
            return NULL;
        }
        SEEN_POOL_LSAN_ROOT(slab);
        pool_committed_bytes += (int64_t)capacity;
        slab->capacity = (uint32_t)capacity;
    }
    slab->free = NULL;
    slab->used = POOL_SLAB_HEADER;
    slab->live = 0;
    slab->trim_live = 0;
    slab->cls = (uint16_t)cls;
    slab->slot = (uint32_t)slot;
    /* ceil(2^32 / slot): exact quotients for offsets below the slab size. */
    slab->reciprocal = (uint32_t)((((uint64_t)1 << 32) + slot - 1) / slot);
    slab->span = cls >= POOL_NUM_CLASSES ? 1
        : (uint32_t)(slot - (cls > 0 ? pool_class_slots[cls - 1] : 0));
    pool_list_push(slab);
    return slab;
}

/* The last object of `slab` was released and its class has other slabs with
 * room: keep a few whole slabs for reuse by any class and hand the rest back
 * to the operating system. */
__attribute__((cold, noinline))
static void pool_slab_retire(PoolSlab *slab) {
    if (!slab->listed && pool_available[slab->cls] == NULL) {
        /* A one-slot slab that was full: it is the class's only slab. */
        slab->free = NULL;
        slab->used = POOL_SLAB_HEADER;
        pool_list_push(slab);
        return;
    }
    if (slab->listed) pool_list_remove(slab);
    if (slab->capacity == POOL_SLAB_SIZE &&
        pool_empty_cached < POOL_EMPTY_CACHE_MAX) {
        /* `used` keeps the dirty extent until a trim purges it; acquisition
           resets the slab when it is taken back. */
        slab->free = NULL;
        pool_empty_cache[pool_empty_cached++] = slab;
        return;
    }
    pool_slab_release(slab);
}

/* Purge every empty slab: the cached ones and each class's sole slab with no
 * live slot. Called on the cold emptying path only. */
__attribute__((cold, noinline))
static void pool_trim_if_idle(void) {
    int64_t idle = pool_committed_bytes - pool_live_bytes;
    if (idle < POOL_TRIM_MIN_IDLE || pool_live_bytes * 8 > pool_committed_bytes)
        return;
    for (int i = 0; i < pool_empty_cached; i++) {
        if (pool_empty_cache[i]->used > POOL_SLAB_HEADER)
            pool_slab_purge_pages(pool_empty_cache[i]);
    }
    for (unsigned cls = 0; cls < POOL_TOTAL_CLASSES; cls++) {
        for (PoolSlab *slab = pool_available[cls]; slab; slab = slab->next) {
            if (slab->live == 0) {
                if (slab->used > POOL_SLAB_HEADER) pool_slab_purge_pages(slab);
            } else if (cls < POOL_NUM_CLASSES) {
                pool_slab_purge_sparse(slab);
            }
        }
    }
}

/* The head slab of class `cls` has no slot left: unlink full slabs until one
 * with room is found, or take a new slab. A full slab is unlinked only here,
 * when allocation reaches it, not when its last slot is handed out; otherwise
 * a release into it followed by an allocation would unlink and relink it on
 * every round of an allocate/release churn. */
__attribute__((cold, noinline))
static PoolSlab *pool_slab_refill(unsigned cls, uint32_t slot) {
    PoolSlab *slab = pool_available[cls];
    while (slab && !slab->free && slab->used + slot > slab->capacity) {
        pool_list_remove(slab);
        slab = pool_available[cls];
    }
    return slab ? slab : pool_slab_acquire(cls);
}

/* One slot of class `cls`; the caller holds the allocator transaction. */
__attribute__((always_inline))
static inline void *seen_pool_take(unsigned cls, uint32_t slot) {
    PoolSlab *slab = pool_available[cls];
    if (__builtin_expect(slab == NULL, 0)) {
        slab = pool_slab_acquire(cls);
        if (!slab) return NULL;
    }
    // Fast path: pop the slab's free list; otherwise bump-allocate.
    void *p = slab->free;
    if (__builtin_expect(p != NULL, 1)) {
        slab->free = seen_pool_read_link(p);
    } else if (__builtin_expect(slab->used + slot <= slab->capacity, 1)) {
        p = (char *)slab + slab->used;
        slab->used += slot;
    } else {
        slab = pool_slab_refill(cls, slot);
        if (!slab) return NULL;
        p = slab->free;
        if (p) {
            slab->free = seen_pool_read_link(p);
        } else {
            p = (char *)slab + slab->used;
            slab->used += slot;
        }
    }
    pool_live_bytes += (int64_t)slot;
    slab->live++;
    SEEN_POOL_UNPOISON(p, slot);
    return p;
}

__attribute__((hot, malloc, always_inline))
static inline void *seen_pool_alloc_body(int64_t size) {
    if (__builtin_expect((uint64_t)(size - 1) >= POOL_MAX_SIZE, 0))
        return seen_try_malloc(size > 0 ? size : 1);
    unsigned cls = pool_size_class((uint64_t)size);
    return seen_pool_take(cls, pool_class_slots[cls]);
}

/* While the process has never had a second thread, nothing else can touch the
 * pool, so the common paths skip the allocator transaction altogether. Any
 * nested call made from inside them (slab acquisition, budget accounting)
 * still takes the transaction itself. */
__attribute__((hot, malloc, always_inline))
static inline void *seen_pool_alloc_inner(int64_t size) {
    if (__builtin_expect(SEEN_PROCESS_SINGLE_THREADED() != 0, 1))
        return seen_pool_alloc_body(size);
    SEEN_ALLOCATOR_SCOPE();
    return seen_pool_alloc_body(size);
}

/* A 48-byte header for a runtime object of owner kind `kind`. Releasing it
 * with seen_pool_free(header, 48) also releases what it owns. */
static void *seen_pool_try_alloc_owner(unsigned kind) {
    void *pointer;
    {
        SEEN_ALLOCATOR_SCOPE();
        pointer = seen_pool_take(POOL_NUM_CLASSES + kind, POOL_OWNER_SLOT);
    }
    if (pointer) seen_allocation_observe(1, 0, pointer, POOL_OWNER_SLOT, 1);
    return pointer;
}

static void *seen_pool_alloc_owner(unsigned kind, const char *context) {
    void *pointer = seen_pool_try_alloc_owner(kind);
    if (!pointer) seen_oom_abort(context, POOL_OWNER_SLOT);
    return pointer;
}

__attribute__((cold, noinline))
static void *seen_pool_alloc_observed(int64_t size) {
    seen_allocation_observer_nested++;
    void *pointer = seen_pool_alloc_inner(size);
    seen_allocation_observer_nested--;
    if (!pointer) seen_oom_abort("pool allocation", size > 0 ? size : 1);
    seen_allocation_observe(1, 0, pointer, size > 0 ? size : 1, 1);
    return pointer;
}

__attribute__((cold, noinline))
static void *seen_pool_alloc_slow(int64_t size) {
    if (__builtin_expect(seen_route_target_tls != NULL, 0)) {
        /* Inside a routed region: bump-allocate from it (design rule R1). */
        /* Same alignment the heap pool gives: a size that is a multiple of
         * 16 (any class with a 16-byte-aligned field, e.g. <4 x float>,
         * is padded to one) gets a 16-byte aligned block, others 8. */
        void *routed = seen_route_alloc(seen_route_target_tls, size,
            (size & 15) == 0 ? 16 : 8);
        if (!routed) seen_oom_abort("pool allocation in region", size > 0 ? size : 1);
        return routed;
    }
    if (__builtin_expect(seen_allocation_observer != NULL, 0) &&
        !seen_allocation_observer_busy) {
        return seen_pool_alloc_observed(size);
    }
    void *pointer = seen_pool_alloc_inner(size);
    if (__builtin_expect(!pointer, 0))
        seen_oom_abort("pool allocation", size > 0 ? size : 1);
    return pointer;
}

/* The common allocation, small enough to inline: a routed request goes
 * straight to its region; an unobserved, single-threaded request of at most
 * 80 bytes pops its class's current slab free list or bumps into the slab.
 * Everything else, including slab refill and acquisition, takes the general
 * path (0.24 WP-6). */
__attribute__((hot, malloc))
void *seen_pool_alloc(int64_t size) {
    SeenRouteRegion *target = seen_route_target_tls;
    if (__builtin_expect(target != NULL, 0)) {
        /* Inside a routed region: bump-allocate from it (design rule R1),
         * with the heap pool's alignment (see seen_pool_alloc_slow). */
        void *routed = seen_route_alloc(target, size, (size & 15) == 0 ? 16 : 8);
        if (!routed) seen_oom_abort("pool allocation in region", size > 0 ? size : 1);
        return routed;
    }
    if (__builtin_expect(SEEN_PROCESS_SINGLE_THREADED() != 0 &&
                         seen_allocation_observer == NULL &&
                         (uint64_t)(size - 1) < 80, 1)) {
        unsigned cls = (unsigned)(size - 1) >> 3;
        uint32_t slot = (uint32_t)(cls + 1) * 8;
        PoolSlab *slab = pool_available[cls];
        if (__builtin_expect(slab != NULL, 1)) {
            void *p = slab->free;
            if (__builtin_expect(p != NULL, 1)) {
                slab->free = seen_pool_read_link(p);
            } else if (__builtin_expect(slab->used + slot <= slab->capacity, 1)) {
                p = (char *)slab + slab->used;
                slab->used += slot;
            } else {
                return seen_pool_alloc_slow(size);
            }
            pool_live_bytes += (int64_t)slot;
            slab->live++;
            SEEN_POOL_UNPOISON(p, slot);
            return p;
        }
    }
    return seen_pool_alloc_slow(size);
}

/* Generic class cleanup also receives malloc-backed native headers. A size
 * alone cannot prove slab provenance: putting a raw header on a free list
 * makes pool_live_bytes negative and retains one raw allocation per cycle.
 * The slab table answers provenance exactly; a pointer outside every slab is
 * released with free(). The allocator guard keeps slab metadata stable
 * throughout the lookup and the release. */
/* Every release that is not a plain return of a valid slot to a slab that
 * keeps other live slots and is already listed: null, observed, foreign,
 * invalid, owner-class and emptying releases. */
__attribute__((cold, noinline))
static void seen_pool_free_general(void *ptr, int64_t size) {
    if (__builtin_expect(!ptr, 0)) return;
    if (__builtin_expect(seen_allocation_observer != NULL, 0) &&
        seen_allocation_observe(4, (uint64_t)(uintptr_t)ptr, NULL, size, 1)) {
        if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
            seen_region_inline_forget_allocation(ptr, size);
        return;
    }
    PoolSlab *slab = pool_slab_of(ptr);
    if (__builtin_expect(slab == NULL, 0)) {
        if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
            seen_region_inline_forget_allocation(ptr, size);
        seen_memory_release_bytes(size > 0 ? size : 1);
        free(ptr); return;
    }
    uint32_t slot = slab->slot;
    uint32_t offset = (uint32_t)((uintptr_t)ptr - (uintptr_t)slab);
    uint32_t relative = offset - POOL_SLAB_HEADER;
    uint32_t index = (uint32_t)(((uint64_t)relative * slab->reciprocal) >> 32);
    /* offset < header wraps `relative` far past `used`. */
    if (__builtin_expect(relative >= slab->used - POOL_SLAB_HEADER ||
                         index * slot != relative, 0)) {
        fputs("Seen pool release is not an allocated slot boundary\n", stderr);
        abort();
    }
    /* The size must name this slab's class: slot - span < size <= slot. */
    uint32_t live = slab->live;
    unsigned cls = slab->cls;
    if (__builtin_expect((uint64_t)((int64_t)slot - size) >= slab->span ||
                         live == 0, 0)) {
        fputs("Seen pool release size class mismatch\n", stderr);
        abort();
    }
    if (__builtin_expect(cls >= POOL_NUM_CLASSES, 0)) {
        seen_pool_release_owner(ptr, cls - POOL_NUM_CLASSES);
        /* Payload drops may release nested owners from this same slab. */
        live = slab->live;
    }
    if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
        seen_region_inline_forget_allocation(ptr, size);
    pool_live_bytes -= (int64_t)slot;
    *(void **)ptr = slab->free;
    SEEN_POOL_POISON_RELEASED(ptr, slot);
    slab->free = ptr;
    slab->live = --live;
    if (live == 0) {
        /* The class's only slab with room stays where it is, so an
           allocate/release pair never leaves the fast path. */
        if (pool_available[cls] != slab || slab->next != NULL)
            pool_slab_retire(slab);
        pool_trim_if_idle();
        return;
    }
    if (__builtin_expect(!slab->listed, 0)) pool_list_requeue(slab);
}

/* The common release, with no call on its way: a valid slot of the stated
 * size goes back to a slab that keeps other live slots, or that is its class's
 * only slab with room. Anything else takes the general path, which
 * repeats every check. */
__attribute__((hot, always_inline))
static inline void seen_pool_free_body(void *ptr, int64_t size) {
    PoolSlab *slab = pool_slab_of(ptr);
    if (__builtin_expect(slab == NULL || seen_allocation_observer != NULL, 0)) {
        seen_pool_free_general(ptr, size);
        return;
    }
    uint32_t slot = slab->slot;
    uint32_t relative = (uint32_t)((uintptr_t)ptr - (uintptr_t)slab) -
        POOL_SLAB_HEADER;
    uint32_t index = (uint32_t)(((uint64_t)relative * slab->reciprocal) >> 32);
    uint32_t live = slab->live;
    if (__builtin_expect(relative >= slab->used - POOL_SLAB_HEADER ||
                         index * slot != relative ||
                         (uint64_t)((int64_t)slot - size) >= slab->span ||
                         live == 0 || slab->cls >= POOL_NUM_CLASSES, 0) ||
        /* Emptying a slab is a plain release only for the class's one slab
           with room, which stays where it is. */
        (live == 1 && (pool_available[slab->cls] != slab || slab->next != NULL ||
                       slab->used > POOL_TRIM_SOLE_SLAB_USED))) {
        seen_pool_free_general(ptr, size);
        return;
    }
    if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
        seen_region_inline_forget_allocation(ptr, size);
    pool_live_bytes -= (int64_t)slot;
    *(void **)ptr = slab->free;
    SEEN_POOL_POISON_RELEASED(ptr, slot);
    slab->free = ptr;
    slab->live = live - 1;
    /* A slab that allocation found full has room again. */
    if (__builtin_expect(!slab->listed, 0)) pool_list_requeue(slab);
}

extern uint64_t seen_unit_singleton;

__attribute__((cold, noinline))
static void seen_pool_free_slow(void *ptr, int64_t size) {
    if (__builtin_expect(ptr == (void*)&seen_unit_singleton, 0)) return;
    /* A region-owned slot is released with its region, never individually. */
    if (__builtin_expect(seen_route_all_tls != NULL, 0) && ptr &&
        seen_route_owner_unpooled(ptr)) return;
    if (__builtin_expect(SEEN_PROCESS_SINGLE_THREADED() != 0, 1)) {
        seen_pool_free_body(ptr, size);
        return;
    }
    SEEN_ALLOCATOR_SCOPE();
    seen_pool_free_body(ptr, size);
}

/* The common release, small enough to inline, under exactly the checks of
 * seen_pool_free_body: a valid slot boundary of a slab that has live slots,
 * a size of the slab's class, and a slab that keeps other live slots or is
 * its class's one slab with room. Region-owned slots are skipped first, as
 * before. Null, the unit singleton and foreign pointers are not in any slab;
 * they, multi-threaded and observed releases, and every failed check take
 * the general path, which repeats each check before acting (0.24 WP-6). */
__attribute__((hot))
void seen_pool_free(void *ptr, int64_t size) {
    PoolSlab *slab;
    if (__builtin_expect(seen_route_all_tls != NULL, 0)) {
        if (ptr == (void*)&seen_unit_singleton) return;
        /* A region-owned slot is released with its region, never individually. */
        if (ptr && seen_route_owner_unpooled(ptr)) return;
    }
    if (__builtin_expect(SEEN_PROCESS_SINGLE_THREADED() == 0 ||
                         seen_allocation_observer != NULL ||
                         seen_route_external_inline_count_tls != 0 ||
                         (slab = pool_slab_of(ptr)) == NULL, 0)) {
        seen_pool_free_slow(ptr, size);
        return;
    }
    uint32_t slot = slab->slot;
    uint32_t relative = (uint32_t)((uintptr_t)ptr - (uintptr_t)slab) -
        POOL_SLAB_HEADER;
    uint32_t index = (uint32_t)(((uint64_t)relative * slab->reciprocal) >> 32);
    uint32_t live = slab->live;
    if (__builtin_expect(relative >= slab->used - POOL_SLAB_HEADER ||
                         index * slot != relative ||
                         (uint64_t)((int64_t)slot - size) >= slab->span ||
                         live == 0 || slab->cls >= POOL_NUM_CLASSES, 0) ||
        /* Emptying a slab is a plain release only for the class's one slab
           with room, which stays where it is. */
        (live == 1 && (pool_available[slab->cls] != slab || slab->next != NULL ||
                       slab->used > POOL_TRIM_SOLE_SLAB_USED))) {
        seen_pool_free_slow(ptr, size);
        return;
    }
    pool_live_bytes -= (int64_t)slot;
    *(void **)ptr = slab->free;
    SEEN_POOL_POISON_RELEASED(ptr, slot);
    slab->free = ptr;
    slab->live = live - 1;
    /* A slab that allocation found full has room again. */
    if (__builtin_expect(!slab->listed, 0)) pool_list_requeue(slab);
}

/* Unsafe owned-handle extraction for the nullable class ABI. The caller
 * supplies the address of an exclusively owned class `C?` slot, not a
 * borrowed view, String, scalar, inline aggregate, or boxed `T?`. Since 0.24
 * (WP-7) such a slot holds the class handle itself, 0 for null (the
 * null-pointer niche): there is no Option header to release. The handle is
 * transferred and the slot is left null. */
extern int32_t seen_string_rc_mode;

int64_t seen_option_take_owned_handle(int64_t *slot) {
    static const char invalid[] =
        "seen_option_take_owned_handle requires an owned Some class handle\n";
    if (!slot || !*slot) {
        fputs(invalid, stderr);
        abort();
    }
    if (seen_string_rc_mode == 1) {
        // 0.23.0 bootstrap seed uses boxed Option<C> (seen_string_rc_enable).
        uint8_t *header = (uint8_t *)(uintptr_t)*slot;
        int64_t payload;
        memcpy(&payload, header + 8, sizeof(payload));
        if (header[0] != 1 || !payload) {
            fputs(invalid, stderr);
            abort();
        }
        int64_t empty = 0;
        memcpy(header + 8, &empty, sizeof(empty));
        header[0] = 0;
        *slot = 0;
        seen_pool_free(header, 24);
        return payload;
    }
    int64_t payload = *slot;
    *slot = 0;
    return payload;
}

// ============================================================================
// Global State
// ============================================================================

static int g_argc = 0;
static char** g_argv = NULL;

// CORE-004E: deterministic inputs are captured exactly once, before Seen user
// code starts. Runtime APIs consult this bounded immutable snapshot instead of
// rereading ambient process state after initialization.
// Native policy grants at most 256 application arguments; argv[0] is captured
// as well so args() remains a faithful process-start snapshot.
#define SEEN_DETERMINISTIC_MAX_ARGS 257
#define SEEN_DETERMINISTIC_MAX_ARG_BYTES 4096
#define SEEN_DETERMINISTIC_MAX_ENV 128
#define SEEN_DETERMINISTIC_MAX_ENV_NAME_BYTES 128
#define SEEN_DETERMINISTIC_MAX_ENV_VALUE_BYTES 4096
#define SEEN_DETERMINISTIC_MAX_CAPTURE_BYTES 65536

typedef struct {
    int initialized;
    int enabled;
    int valid;
    int argc;
    char args[SEEN_DETERMINISTIC_MAX_ARGS][SEEN_DETERMINISTIC_MAX_ARG_BYTES + 1];
    int env_count;
    char env_names[SEEN_DETERMINISTIC_MAX_ENV][SEEN_DETERMINISTIC_MAX_ENV_NAME_BYTES + 1];
    char env_values[SEEN_DETERMINISTIC_MAX_ENV][SEEN_DETERMINISTIC_MAX_ENV_VALUE_BYTES + 1];
    int64_t epoch_seconds;
    uint64_t seed;
} SeenDeterministicRuntimeInputs;

static SeenDeterministicRuntimeInputs g_seen_deterministic_inputs = {0};

static int seen_deterministic_bounded_length(const char *text,
                                             size_t maximum,
                                             size_t *out_length) {
    if (!text || !out_length) return 0;
    for (size_t length = 0; length <= maximum; length++) {
        if (text[length] == '\0') {
            *out_length = length;
            return 1;
        }
    }
    return 0;
}

static int seen_deterministic_parse_u64(const char *text, uint64_t maximum,
                                        uint64_t *out_value) {
    if (!text || !*text || !out_value) return 0;
    uint64_t value = 0;
    for (const unsigned char *cursor = (const unsigned char *)text;
         *cursor; cursor++) {
        if (*cursor < '0' || *cursor > '9') return 0;
        uint64_t digit = (uint64_t)(*cursor - '0');
        if (value > (maximum - digit) / UINT64_C(10)) return 0;
        value = value * UINT64_C(10) + digit;
    }
    *out_value = value;
    return 1;
}

static int seen_deterministic_env_name_valid(const char *name, size_t length) {
    if (!name || length == 0 ||
        length > SEEN_DETERMINISTIC_MAX_ENV_NAME_BYTES) return 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)name[index];
        int alpha = (byte >= 'a' && byte <= 'z') ||
                    (byte >= 'A' && byte <= 'Z');
        int digit = byte >= '0' && byte <= '9';
        if (!alpha && !digit && byte != '_') return 0;
        if (index == 0 && digit) return 0;
    }
    return 1;
}

static const char *seen_deterministic_snapshot_env(const char *name) {
    if (!name || !g_seen_deterministic_inputs.enabled ||
        !g_seen_deterministic_inputs.valid) return NULL;
    for (int index = 0; index < g_seen_deterministic_inputs.env_count;
         index++) {
        if (strcmp(g_seen_deterministic_inputs.env_names[index], name) == 0) {
            return g_seen_deterministic_inputs.env_values[index];
        }
    }
    return NULL;
}

static void seen_deterministic_capture_inputs_once(int argc, char **argv) {
    SeenDeterministicRuntimeInputs *inputs = &g_seen_deterministic_inputs;
    if (inputs->initialized) return;
    inputs->initialized = 1;
    inputs->valid = 1;
    const char *enabled = getenv("SEEN_DETERMINISTIC");
    if (!enabled || strcmp(enabled, "1") != 0) return;
    inputs->enabled = 1;

    if (argc < 0 || argc > SEEN_DETERMINISTIC_MAX_ARGS) {
        inputs->valid = 0;
        return;
    }
    size_t total = 0;
    inputs->argc = argc;
    for (int index = 0; index < argc; index++) {
        if (!argv || !argv[index]) {
            inputs->valid = 0;
            return;
        }
        size_t length = 0;
        if (!seen_deterministic_bounded_length(argv[index],
                SEEN_DETERMINISTIC_MAX_ARG_BYTES, &length) ||
            total > SEEN_DETERMINISTIC_MAX_CAPTURE_BYTES - length) {
            inputs->valid = 0;
            return;
        }
        memcpy(inputs->args[index], argv[index], length + 1);
        total += length;
    }

#ifdef _WIN32
    char **environment = _environ;
#else
    extern char **environ;
    char **environment = environ;
#endif
    for (char **entry = environment; entry && *entry; entry++) {
        size_t name_length = 0;
        while (name_length <= SEEN_DETERMINISTIC_MAX_ENV_NAME_BYTES &&
               (*entry)[name_length] != '=' &&
               (*entry)[name_length] != '\0') {
            name_length++;
        }
        if (name_length > SEEN_DETERMINISTIC_MAX_ENV_NAME_BYTES) {
            inputs->valid = 0;
            return;
        }
        if ((*entry)[name_length] == '\0') continue;
        const char *separator = *entry + name_length;
        size_t value_length = 0;
        if (!seen_deterministic_env_name_valid(*entry, name_length) ||
            !seen_deterministic_bounded_length(separator + 1,
                SEEN_DETERMINISTIC_MAX_ENV_VALUE_BYTES, &value_length) ||
            inputs->env_count >= SEEN_DETERMINISTIC_MAX_ENV ||
            total > SEEN_DETERMINISTIC_MAX_CAPTURE_BYTES - name_length ||
            total + name_length >
                SEEN_DETERMINISTIC_MAX_CAPTURE_BYTES - value_length) {
            inputs->valid = 0;
            return;
        }
        int slot = inputs->env_count++;
        memcpy(inputs->env_names[slot], *entry, name_length);
        inputs->env_names[slot][name_length] = '\0';
        memcpy(inputs->env_values[slot], separator + 1, value_length + 1);
        total += name_length + value_length;
    }

    uint64_t epoch = 0;
    uint64_t seed = 0;
    const char *epoch_text = seen_deterministic_snapshot_env(
        "SOURCE_DATE_EPOCH");
    const char *seed_text = seen_deterministic_snapshot_env(
        "SEEN_DETERMINISTIC_SEED");
    const char *hash_seed = seen_deterministic_snapshot_env("SEEN_HASH_SEED");
    const char *timezone = seen_deterministic_snapshot_env("TZ");
    const char *lc_all = seen_deterministic_snapshot_env("LC_ALL");
    const char *lang = seen_deterministic_snapshot_env("LANG");
    const char *locale = lc_all && *lc_all ? lc_all : lang;
    if (!seen_deterministic_parse_u64(epoch_text, UINT64_C(9223372036),
                                      &epoch) ||
        !seen_deterministic_parse_u64(seed_text, UINT64_MAX, &seed) ||
        (hash_seed && strcmp(hash_seed, seed_text) != 0) ||
        !timezone || strcmp(timezone, "UTC") != 0 || !locale ||
        (strcmp(locale, "C") != 0 && strcmp(locale, "POSIX") != 0 &&
         strcmp(locale, "C.UTF-8") != 0 && strcmp(locale, "C.utf8") != 0)) {
        inputs->valid = 0;
        return;
    }
    inputs->epoch_seconds = (int64_t)epoch;
    inputs->seed = seed;
}

int32_t seen_deterministic_runtime_status(void) {
    if (!g_seen_deterministic_inputs.enabled) return 0;
    return g_seen_deterministic_inputs.valid ? 1 : -1;
}

static inline int seen_string_rc_active(void);
static SeenString seen_runtime_copy_string_slice(const char* src, int64_t len,
    const char* context);

SeenString seen_deterministic_argument_view(int64_t index,
                                            int32_t *out_status) {
    SeenString empty = {0, ""};
    if (!out_status) return empty;
    *out_status = -1;
    if (seen_deterministic_runtime_status() != 1) return empty;
    if (index < 0 || index >= g_seen_deterministic_inputs.argc) {
        *out_status = 1;
        return empty;
    }
    size_t length = 0;
    char *value = g_seen_deterministic_inputs.args[index];
    if (!seen_deterministic_bounded_length(value,
            SEEN_DETERMINISTIC_MAX_ARG_BYTES, &length)) return empty;
    *out_status = 0;
    if (seen_string_rc_active()) {
        return seen_runtime_copy_string_slice(value, (int64_t)length,
            "seen_deterministic_argument_view");
    }
    SeenString result = {(int64_t)length, value};
    return result;
}

SeenString seen_deterministic_environment_view(SeenString name,
                                               int32_t *out_status) {
    SeenString empty = {0, ""};
    if (!out_status) return empty;
    *out_status = -1;
    if (seen_deterministic_runtime_status() != 1 || seen_str_len(name) <= 0 ||
        seen_str_len(name) > SEEN_DETERMINISTIC_MAX_ENV_NAME_BYTES || !seen_str_ptr(&name) ||
        !seen_deterministic_env_name_valid(seen_str_ptr(&name), (size_t)seen_str_len(name))) {
        return empty;
    }
    for (int index = 0; index < g_seen_deterministic_inputs.env_count;
         index++) {
        size_t name_length = 0;
        if (!seen_deterministic_bounded_length(
                g_seen_deterministic_inputs.env_names[index],
                SEEN_DETERMINISTIC_MAX_ENV_NAME_BYTES, &name_length)) {
            return empty;
        }
        if (name_length != (size_t)seen_str_len(name) ||
            memcmp(seen_str_ptr(&name), g_seen_deterministic_inputs.env_names[index],
                name_length) != 0) continue;
        size_t value_length = 0;
        char *value = g_seen_deterministic_inputs.env_values[index];
        if (!seen_deterministic_bounded_length(value,
                SEEN_DETERMINISTIC_MAX_ENV_VALUE_BYTES, &value_length)) {
            return empty;
        }
        *out_status = 0;
        if (seen_string_rc_active()) {
            return seen_runtime_copy_string_slice(value, (int64_t)value_length,
                "seen_deterministic_environment_view");
        }
        SeenString result = {(int64_t)value_length, value};
        return result;
    }
    *out_status = 1;
    return empty;
}

int32_t seen_reexec_current_process(void) {
    if (g_argc <= 0 || !g_argv || !g_argv[0]) return -1;
#if defined(__linux__)
    // /proc/self/exe avoids PATH lookup, symlink races, and ambiguity when the
    // compiler was originally launched through a relative argv[0]. execv
    // preserves the validated environment and original argument vector.
    execv("/proc/self/exe", g_argv);
    return -1;
#else
    // Native Seen does not yet define deterministic executable identity on
    // Windows or macOS. Do not silently continue with a stale runtime snapshot.
    return -2;
#endif
}

static _Thread_local int64_t g_seen_error_code = 0;
static _Thread_local int64_t g_seen_error_subsystem = 0;
static _Thread_local char g_seen_error_message[256] = {0};
static _Thread_local int64_t g_seen_error_message_len = 0;

int64_t seen_error_code(void) {
    return g_seen_error_code;
}

int64_t seen_error_subsystem(void) {
    return g_seen_error_subsystem;
}

void seen_error_clear(void) {
    g_seen_error_code = 0;
    g_seen_error_subsystem = 0;
    g_seen_error_message[0] = '\0';
    g_seen_error_message_len = 0;
}

int64_t seen_error_message_ptr(void) {
    return (int64_t)(intptr_t)g_seen_error_message;
}

int64_t seen_error_message_len(void) {
    return g_seen_error_message_len;
}

void seen_error_set_cstr(int64_t subsystem, int64_t code, const char* message) {
    if (!message) {
        message = "";
    }

    g_seen_error_subsystem = subsystem;
    g_seen_error_code = code;
    g_seen_error_message_len = (int64_t)snprintf(
        g_seen_error_message,
        sizeof(g_seen_error_message),
        "%s",
        message
    );

    if (g_seen_error_message_len < 0) {
        g_seen_error_message_len = 0;
        g_seen_error_message[0] = '\0';
    } else if (g_seen_error_message_len >= (int64_t)sizeof(g_seen_error_message)) {
        g_seen_error_message_len = (int64_t)sizeof(g_seen_error_message) - 1;
    }
}

// ============================================================================
// Fallible allocation budget
// ============================================================================

#define SEEN_ERROR_SUBSYSTEM_MEMORY 2
#define SEEN_ERROR_OUT_OF_MEMORY 1
#define SEEN_ERROR_ALLOCATION_OVERFLOW 2

static int g_seen_memory_initialized = 0;
static int64_t g_seen_memory_limit_bytes = 0;
static int64_t g_seen_memory_used_bytes = 0;
static int64_t g_seen_memory_peak_bytes = 0;
static int64_t g_seen_memory_allocation_failures = 0;

static void seen_memory_init_from_env_once(void) {
    SEEN_ALLOCATOR_SCOPE();
    if (g_seen_memory_initialized) return;
    g_seen_memory_initialized = 1;

    const char* env_limit = g_seen_deterministic_inputs.enabled
        ? seen_deterministic_snapshot_env("SEEN_MEMORY_LIMIT_BYTES")
        : getenv("SEEN_MEMORY_LIMIT_BYTES");
    if (!env_limit || env_limit[0] == '\0') return;

    char* end = NULL;
    errno = 0;
    long long parsed = strtoll(env_limit, &end, 10);
    if (errno == 0 && end && *end == '\0' && parsed > 0) {
        g_seen_memory_limit_bytes = (int64_t)parsed;
    }
}

static bool seen_memory_can_reserve(int64_t old_size, int64_t new_size) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();

    if (old_size < 0 || new_size < 0) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_ALLOCATION_OVERFLOW,
            "invalid allocation size");
        return false;
    }

    int64_t base = g_seen_memory_used_bytes;
    if (old_size > base) old_size = base;
    int64_t after_release = base - old_size;
    if (INT64_MAX - after_release < new_size) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_ALLOCATION_OVERFLOW,
            "allocation size overflow");
        return false;
    }

    int64_t projected = after_release + new_size;
    if (g_seen_memory_limit_bytes > 0 && projected > g_seen_memory_limit_bytes) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_OUT_OF_MEMORY,
            "Seen memory budget exceeded");
        return false;
    }

    return true;
}

static void seen_memory_commit_reservation(int64_t old_size, int64_t new_size) {
    SEEN_ALLOCATOR_SCOPE();
    int64_t base = g_seen_memory_used_bytes;
    if (old_size > base) old_size = base;
    g_seen_memory_used_bytes = base - old_size + new_size;
    if (g_seen_memory_used_bytes > g_seen_memory_peak_bytes) {
        g_seen_memory_peak_bytes = g_seen_memory_used_bytes;
    }
}

static void seen_memory_release_reservation(int64_t size) {
    SEEN_ALLOCATOR_SCOPE();
    if (size <= 0) return;
    if (size > g_seen_memory_used_bytes) {
        g_seen_memory_used_bytes = 0;
    } else {
        g_seen_memory_used_bytes -= size;
    }
}

void seen_memory_set_limit_bytes(int64_t bytes) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();
    if (bytes < 0) bytes = 0;
    g_seen_memory_limit_bytes = bytes;
}

int64_t seen_memory_limit_bytes(void) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();
    return g_seen_memory_limit_bytes;
}

int64_t seen_memory_used_bytes(void) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();
    // Allocator capacity is reserved, not used: pool slabs and link slabs
    // count only their live slots. The budget still charges full capacity.
    return g_seen_memory_used_bytes - pool_committed_bytes + pool_live_bytes -
        seen_link_idle_capacity_bytes();
}

int64_t seen_memory_reserved_bytes(void) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();
    return pool_committed_bytes - pool_live_bytes +
        seen_link_idle_capacity_bytes();
}

int64_t seen_memory_peak_bytes(void) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();
    return g_seen_memory_peak_bytes;
}

int64_t seen_memory_allocation_failures(void) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();
    return g_seen_memory_allocation_failures;
}

int64_t seen_memory_remaining_bytes(void) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_init_from_env_once();
    if (g_seen_memory_limit_bytes <= 0) return INT64_MAX;
    if (g_seen_memory_used_bytes >= g_seen_memory_limit_bytes) return 0;
    return g_seen_memory_limit_bytes - g_seen_memory_used_bytes;
}

int64_t seen_memory_try_reserve_bytes(int64_t size) {
    SEEN_ALLOCATOR_SCOPE();
    if (!seen_memory_can_reserve(0, size)) return 0;
    seen_memory_commit_reservation(0, size);
    return 1;
}

void seen_memory_release_bytes(int64_t size) {
    SEEN_ALLOCATOR_SCOPE();
    seen_memory_release_reservation(size);
}

SeenMemoryStats seen_memory_stats(void) {
    SEEN_ALLOCATOR_SCOPE();
    SeenMemoryStats stats = {
        seen_memory_limit_bytes(),
        seen_memory_used_bytes(),
        seen_memory_peak_bytes(),
        seen_memory_allocation_failures()
    };
    return stats;
}

SeenMemorySnapshot seen_memory_snapshot(void) {
    SEEN_ALLOCATOR_SCOPE();
    SeenMemorySnapshot snapshot = {
        seen_memory_limit_bytes(),
        seen_memory_used_bytes(),
        seen_memory_peak_bytes(),
        seen_memory_remaining_bytes(),
        seen_memory_allocation_failures()
    };
    return snapshot;
}

void* seen_try_malloc(int64_t size) {
    SEEN_ALLOCATOR_SCOPE();
    if (size <= 0) size = 1;
    if (!seen_memory_can_reserve(0, size)) return NULL;
    void* ptr = malloc((size_t)size);
    if (!ptr) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_OUT_OF_MEMORY,
            "malloc failed");
        return NULL;
    }
    seen_memory_commit_reservation(0, size);
    seen_allocation_observe(1, 0, ptr, size, 0);
    return ptr;
}

void* seen_try_calloc(int64_t count, int64_t size) {
    SEEN_ALLOCATOR_SCOPE();
    if (count <= 0 || size <= 0) {
        count = 1;
        size = 1;
    }
    if (count > INT64_MAX / size) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_ALLOCATION_OVERFLOW,
            "calloc size overflow");
        return NULL;
    }
    int64_t total = count * size;
    if (!seen_memory_can_reserve(0, total)) return NULL;
    void* ptr = calloc((size_t)count, (size_t)size);
    if (!ptr) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_OUT_OF_MEMORY,
            "calloc failed");
        return NULL;
    }
    seen_memory_commit_reservation(0, total);
    seen_allocation_observe(1, 0, ptr, total, 0);
    return ptr;
}

void* seen_try_realloc(void* old, int64_t old_size, int64_t new_size) {
    SEEN_ALLOCATOR_SCOPE();
    if (new_size <= 0) new_size = 1;
    if (old_size < 0) old_size = 0;
    if (__builtin_expect(seen_route_all_tls != NULL, 0) && old) {
        /* Allocation follows the owner: a region-owned block is resized
         * inside its own region whatever the current routing target is. */
        SeenRouteRegion* region = seen_route_owner_slow(old);
        if (region) {
            return seen_route_realloc(region, old, old_size, new_size, 16);
        }
    }
    if (!seen_memory_can_reserve(old ? old_size : 0, new_size)) return NULL;
    uint64_t old_address = (uint64_t)(uintptr_t)old;
    void* ptr = realloc(old, (size_t)new_size);
    if (!ptr) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_OUT_OF_MEMORY,
            "realloc failed");
        return NULL;
    }
    seen_memory_commit_reservation(old_address ? old_size : 0, new_size);
    seen_allocation_observe(2, old_address, ptr, new_size, 0);
    return ptr;
}

static void seen_allocation_failure_exit(void) {
    fflush(stderr);
    _Exit(134);
}

#if !defined(_WIN32) && !defined(__ANDROID__)
/* glibc's backtrace() dlopens the unwinder (libgcc_s) on first use. Loading
 * it at startup made every program map and touch ~400 KB it almost never
 * needs. Instead startup reserves address space that is never touched (no
 * RSS, no commit), and an allocation failure returns it just before the
 * first backtrace, so the unwinder still loads when RLIMIT_AS is exhausted. */
#define SEEN_BACKTRACE_RESERVE_BYTES ((size_t)4 << 20)
static void* seen_backtrace_reserve;

static void seen_runtime_reserve_backtrace(void) {
    if (seen_backtrace_reserve) return;
    void* reserve = mmap(NULL, SEEN_BACKTRACE_RESERVE_BYTES, PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (reserve != MAP_FAILED) seen_backtrace_reserve = reserve;
}

static void seen_runtime_release_backtrace_reserve(void) {
    void* reserve = __atomic_exchange_n(&seen_backtrace_reserve, NULL,
        __ATOMIC_ACQ_REL);
    if (reserve) munmap(reserve, SEEN_BACKTRACE_RESERVE_BYTES);
}
#endif

static void seen_runtime_print_backtrace(void) {
#if !defined(_WIN32) && !defined(__ANDROID__)
    seen_runtime_release_backtrace_reserve();
    void* frames[32];
    int count = backtrace(frames, 32);
    fprintf(stderr, "Seen runtime backtrace (%d frames):\n", count);
    fflush(stderr);
    // Allocation failures land here with memory exhausted, so print without
    // allocating; backtrace_symbols would need malloc.
    backtrace_symbols_fd(frames, count, 2);
#endif
}


static int64_t seen_aligned_accounted_size(int64_t size, int64_t alignment) {
    if (alignment <= 0) alignment = 32;
    if (size <= 0) size = alignment;
    size_t aligned = seen_align_up((size_t)size, (size_t)alignment);
    if (aligned > (size_t)INT64_MAX) return INT64_MAX;
    return (int64_t)aligned;
}

void* seen_value_try_malloc(int64_t size) {
    SeenRouteRegion* target = seen_route_target_tls;
    if (__builtin_expect(target != NULL, 0)) {
        return seen_route_alloc(target, size, 16);
    }
    return seen_try_malloc(size);
}

void* seen_checked_malloc(int64_t size) {
    void* ptr = seen_value_try_malloc(size);
    if (!ptr) seen_oom_abort("compiler-emitted allocation", size);
    return ptr;
}

void* seen_checked_realloc(void* old, int64_t old_size, int64_t new_size) {
    void* ptr = old ? seen_try_realloc(old, old_size, new_size)
                    : seen_value_try_malloc(new_size);
    if (!ptr) seen_oom_abort("compiler-emitted reallocation", new_size);
    return ptr;
}

void* seen_try_aligned_realloc(void* old, int64_t old_size, int64_t new_size,
    int64_t alignment) {
    SEEN_ALLOCATOR_SCOPE();
    if (alignment <= 0) alignment = 32;
    if (new_size <= 0) new_size = alignment;
    uint64_t old_address = (uint64_t)(uintptr_t)old;
    int64_t old_accounted = old ? seen_aligned_accounted_size(old_size, alignment) : 0;
    int64_t new_accounted = seen_aligned_accounted_size(new_size, alignment);
    size_t aligned_size = (size_t)new_accounted;
    if (__builtin_expect(seen_route_all_tls != NULL, 0) && old) {
        SeenRouteRegion* region = seen_route_owner_slow(old);
        if (region) {
            return seen_route_realloc(region, old, old_size, new_size, alignment);
        }
    }
    if (!seen_memory_can_reserve(old_accounted, new_accounted)) {
        return NULL;
    }

#ifdef SEEN_WIN32_ALIGNED
    void* p = _aligned_realloc(old, aligned_size, (size_t)alignment);
    if (!p) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_OUT_OF_MEMORY,
            "aligned realloc failed");
        return NULL;
    }
#else
    void* p = aligned_alloc((size_t)alignment, aligned_size);
    if (!p) {
        g_seen_memory_allocation_failures++;
        seen_error_set_cstr(SEEN_ERROR_SUBSYSTEM_MEMORY,
            SEEN_ERROR_OUT_OF_MEMORY,
            "aligned allocation failed");
        return NULL;
    }
    if (old) {
        size_t copy_size = (size_t)(old_size < new_size ? old_size : new_size);
        memcpy(p, old, copy_size);
        seen_allocation_observer_reallocating++;
        free(old);
        seen_allocation_observer_reallocating--;
    }
#endif
    seen_memory_commit_reservation(old_accounted, new_accounted);
    seen_allocation_observe(2, old_address, p, new_accounted, -alignment);
    return p;
}

void* seen_checked_aligned_alloc(int64_t alignment, int64_t size) {
    SeenRouteRegion* target = seen_route_target_tls;
    void* ptr;
    if (__builtin_expect(target != NULL, 0)) {
        if (alignment <= 0) alignment = 32;
        if (size <= 0) size = alignment;
        ptr = seen_route_alloc(target, size, alignment);
    } else {
        ptr = seen_try_aligned_realloc(NULL, 0, size, alignment);
    }
    if (!ptr) seen_oom_abort("compiler-emitted aligned allocation", size);
    return ptr;
}

// ============================================================================
// Region routing glue (seen_link.c, docs/design/safety-link-abi.md)
// ============================================================================

static void* seen_link_raw_alloc(size_t bytes) {
    return seen_try_malloc((int64_t)bytes);
}

static void seen_link_raw_free(void* pointer, size_t bytes) {
    seen_memory_release_reservation((int64_t)bytes);
    free(pointer);
}

static void seen_link_raw_oom(const char* context, int64_t bytes) {
    seen_oom_abort(context, bytes);
    abort();
}

static void seen_link_raw_uncharge(size_t bytes) {
    seen_memory_release_reservation((int64_t)bytes);
}

static int seen_link_raw_recharge(size_t bytes) {
    return seen_memory_try_reserve_bytes((int64_t)bytes) != 0;
}

/* Called by the observed libc free while this thread has a live routed
 * region. Returns 1 when the pointer is region-owned: the caller must then
 * not free it (the region releases it). Region memory is accounted per chunk,
 * and every budgeted release helper below recognises region-owned pointers
 * before it touches the budget, so nothing needs correcting here. */
static int seen_route_release_owned(void *pointer) {
    return pointer && seen_route_owner_slow(pointer) ? 1 : 0;
}

/* Allocate a buffer that belongs to `owner` (an array header): in the
 * owner's region when the owner is region-owned, else on the heap.
 * alignment 0 selects the plain malloc path. */
static void* seen_owner_try_alloc(const void* owner, int64_t size, int64_t alignment) {
    SeenRouteRegion* region = seen_route_owner(owner);
    if (__builtin_expect(region != NULL, 0)) {
        if (alignment <= 0) return seen_route_alloc(region, size, 16);
        if (size <= 0) size = alignment;
        return seen_route_alloc(region, size, alignment);
    }
    if (alignment <= 0) return seen_try_malloc(size);
    return seen_try_aligned_realloc(NULL, 0, size, alignment);
}

/* Grow or create an array buffer. An existing buffer is resized where it
 * lives; the first buffer of an empty array goes where the header lives. */
static void* seen_array_buffer_try_realloc(SeenArray* arr, int64_t old_bytes,
    int64_t new_bytes) {
    if (arr && !arr->data) return seen_owner_try_alloc(arr, new_bytes, 32);
    return seen_try_aligned_realloc(arr ? arr->data : NULL, old_bytes, new_bytes, 32);
}

void seen_checked_free(void* pointer, int64_t size) {
    if (!pointer) return;
    if (seen_route_owner(pointer)) return;
    if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
        seen_region_inline_forget_allocation(pointer, size);
    seen_memory_release_reservation(size > 0 ? size : 1);
    free(pointer);
}

/* Ephemeral destruction continuations. This is one scoped vector, not an
 * object-address map: callbacks own no persistent metadata and never recurse
 * along the selected chain. The inline buffer bounds ordinary call-stack use;
 * deeper chains consume the normal memory budget on the nonregional heap. */
typedef struct {
    int64_t owner;
    SeenDropFrameStep step;
    size_t previous;
    size_t state_bytes;
} SeenDropFrame;
typedef struct {
    unsigned char* data;
    size_t used;
    size_t capacity;
    size_t top;
    unsigned char* initial;
} SeenDropFrames;

void seen_drop_frames_push(void* worklist, int64_t owner,
    SeenDropFrameStep step, int64_t state_bytes) {
    SeenDropFrames* frames = (SeenDropFrames*)worklist;
    if (!frames || !owner || !step || state_bytes < 8 ||
        (uint64_t)state_bytes > (uint64_t)INT64_MAX - sizeof(SeenDropFrame) - 7)
        seen_oom_abort("invalid drop continuation geometry", state_bytes);
    size_t padded = ((size_t)state_bytes + 7) & ~(size_t)7;
    size_t bytes = sizeof(SeenDropFrame) + padded;
    if (frames->used > (size_t)INT64_MAX - bytes)
        seen_oom_abort("drop continuation overflow", INT64_MAX);
    size_t required = frames->used + bytes;
    if (required > frames->capacity) {
        size_t capacity = frames->capacity;
        while (capacity < required) {
            if (capacity > (size_t)INT64_MAX / 2) { capacity = required; break; }
            capacity *= 2;
        }
        /* Deliberately bypass seen_value_try_malloc: a caller's active user
         * region must never own this transient runtime control storage. */
        unsigned char* next;
        if (frames->data == frames->initial) {
            next = seen_try_malloc((int64_t)capacity);
            if (next) memcpy(next, frames->data, frames->used);
        } else {
            next = seen_try_realloc(frames->data,
                (int64_t)frames->capacity, (int64_t)capacity);
        }
        if (!next) seen_oom_abort("drop continuation allocation", (int64_t)capacity);
        frames->data = next;
        frames->capacity = capacity;
    }
    size_t offset = frames->used;
    SeenDropFrame* frame = (SeenDropFrame*)(frames->data + offset);
    frame->owner = owner;
    frame->step = step;
    frame->previous = frames->top;
    frame->state_bytes = padded;
    memset(frame + 1, 0, padded);
    frames->used = required;
    frames->top = offset;
}

void seen_drop_frames_finish(void* worklist) {
    SeenDropFrames* frames = (SeenDropFrames*)worklist;
    if (!frames || frames->used == 0 || frames->top >= frames->used)
        seen_oom_abort("invalid drop continuation completion", 0);
    SeenDropFrame* frame = (SeenDropFrame*)(frames->data + frames->top);
    size_t previous = frame->previous;
    frames->used = frames->top;
    frames->top = previous;
}

void seen_drop_frames_run(int64_t owner, SeenDropFrameStep step,
    int64_t state_bytes) {
    if (!owner) return;
    _Alignas(8) unsigned char initial[4096];
    SeenDropFrames frames = {initial, 0, sizeof(initial), SIZE_MAX, initial};
    SeenRouteRegion* saved_cleanup = seen_route_chain_cleanup_tls;
    SeenRouteRegion* owner_region = seen_route_owner((void*)(uintptr_t)owner);
    if (owner_region && owner_region == seen_route_finalizing_tls)
        seen_route_chain_cleanup_tls = owner_region;
    seen_drop_frames_push(&frames, owner, step, state_bytes);
    while (frames.used) {
        SeenDropFrame* frame = (SeenDropFrame*)(frames.data + frames.top);
        /* Copy these values before entering user/compiler code. push may grow
         * the vector; callbacks must not use their state pointer after push. */
        int64_t current = frame->owner;
        SeenDropFrameStep callback = frame->step;
        void* state = frame + 1;
        callback(current, &frames, state);
    }
    if (frames.data != initial)
        seen_checked_free(frames.data, (int64_t)frames.capacity);
    seen_route_chain_cleanup_tls = saved_cleanup;
}

/* Runtime containers (Vec, HashMap, BTreeMap, LinkedList, Map, SmallVec,
 * ByteArray, ByteBuffer, primitive buffers). A container header is a value
 * like any other: it comes from the current routing target. Everything the
 * container owns (buffers, nodes, key copies) is allocated where its header
 * lives, so a region container stays in its region and a heap container
 * stays on the heap whatever is routing when it grows. Releasing storage of
 * a region container is a no-op (seen_runtime_free_budgeted). */
static void* seen_container_try_alloc(const void* owner, int64_t size) {
    if (!owner) return seen_value_try_malloc(size);
    return seen_owner_try_alloc(owner, size, 0);
}

static void* seen_container_try_calloc(const void* owner, int64_t count, int64_t size) {
    if (count <= 0 || size <= 0) {
        count = 1;
        size = 1;
    }
    if (count > INT64_MAX / size) return NULL;
    SeenRouteRegion* region = owner ? seen_route_owner(owner) : seen_route_target_tls;
    if (__builtin_expect(region != NULL, 0)) {
        void* block = seen_route_alloc(region, count * size, 16);
        if (block) memset(block, 0, (size_t)(count * size));
        return block;
    }
    return seen_try_calloc(count, size);
}

static void* seen_container_try_realloc(const void* owner, void* old,
    int64_t old_size, int64_t new_size) {
    if (!old) return seen_container_try_alloc(owner, new_size);
    return seen_try_realloc(old, old_size, new_size);   /* follows `old` */
}

/* 1 when `container` is region-owned: destroying it is then a no-op. */
static int seen_container_in_region(const void* container) {
    return seen_route_owner(container) != NULL;
}

void seen_aligned_buffer_free(void* ptr, int64_t size, int64_t alignment) {
    if (!ptr || seen_route_owner(ptr)) return;
    if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
        seen_region_inline_forget_allocation(ptr, size);
    seen_memory_release_reservation(seen_aligned_accounted_size(size, alignment));
    seen_aligned_free(ptr);
}

/* Temporary inline aggregate storage follows its actual LLVM ABI alignment.
 * Both directions take the same compile-time type contract; no guessed stride,
 * hidden format bit, or allocation-header lookup is required. */
void* seen_inline_storage_alloc(int64_t bytes, int64_t alignment) {
    if (bytes <= 0 || alignment <= 0 || (alignment & (alignment - 1)) != 0) {
        fprintf(stderr, "seen_inline_storage_alloc: invalid type layout\n");
        abort();
    }
    if (alignment <= 16) return seen_pool_alloc(bytes);
    return seen_checked_aligned_alloc(alignment, bytes);
}

/* Coroutine frames outlive the call which creates them, including its region. */
void* seen_inline_storage_alloc_owned(int64_t bytes, int64_t alignment) {
    SeenRouteRegion* saved = seen_route_target_tls;
    seen_route_target_tls = NULL;
    void* storage = seen_inline_storage_alloc(bytes, alignment);
    seen_route_target_tls = saved;
    return storage;
}

void seen_inline_storage_free(void* storage, int64_t bytes, int64_t alignment) {
    if (bytes <= 0 || alignment <= 0 || (alignment & (alignment - 1)) != 0) {
        fprintf(stderr, "seen_inline_storage_free: invalid type layout\n");
        abort();
    }
    if (alignment <= 16) seen_pool_free(storage, bytes);
    else seen_aligned_buffer_free(storage, bytes, alignment);
}

/* Immutable value objects carry a reference-count word immediately before
 * their payload. Prefix padding is only the payload's ordinary alignment.
 * Region objects use the same sentinel protocol as immutable String buffers. */
void* seen_value_alloc(int64_t bytes, int64_t alignment) {
    if (alignment < 8) alignment = 8;
    if (bytes <= 0 || alignment <= 0 || (alignment & (alignment - 1)) != 0 ||
        bytes > INT64_MAX - alignment) {
        seen_oom_abort("immutable value object layout", bytes);
    }
    int64_t total = bytes + alignment;
    if (total > INT64_MAX - (alignment - 1))
        seen_oom_abort("immutable value object alignment", total);
    total = (total + alignment - 1) & ~(alignment - 1);
    void* raw;
    if (seen_route_target_tls) {
        raw = seen_route_alloc(seen_route_target_tls, total, alignment);
        if (!raw) seen_oom_abort("immutable value object in region", total);
    } else if (alignment <= 16) {
        raw = seen_pool_alloc(total);
    } else {
        raw = seen_try_aligned_realloc(NULL, 0, total, alignment);
        if (!raw) seen_oom_abort("immutable value object", total);
    }
    void* payload = (char*)raw + alignment;
    ((int64_t*)payload)[-1] = seen_route_target_tls ? SEEN_RC_HEADER_REGION : 1;
    return payload;
}

/* A generated Copy object has a lifetime independent of a lexical region.
 * Keep the explicit routed allocator above for region-owned C capabilities;
 * production reference-counted values always own a real heap count. */
void* seen_value_alloc_owned(int64_t bytes, int64_t alignment) {
    SeenRouteRegion* saved = seen_route_target_tls;
    seen_route_target_tls = NULL;
    void* value = seen_value_alloc(bytes, alignment);
    seen_route_target_tls = saved;
    return value;
}

/* A value object proven to stay in the current region, with 8-byte aligned
 * fields that own nothing. Its count word is never touched. */
void* seen_region_value_alloc(int64_t bytes) {
    SeenRouteRegion* region = seen_route_target_tls;
    if (__builtin_expect(region != NULL && bytes > 0 && bytes <= 4096, 1)) {
        SeenRouteChunk* chunk = region->chunk;
        char* block = (char*)seen_route_align_up((uintptr_t)chunk->cursor, 8);
        const int64_t total = ((bytes + 7) & ~(int64_t)7) + 8;
        if (__builtin_expect(block <= chunk->end && total <= chunk->end - block, 1)) {
            chunk->cursor = block + total;
            region->last_block = block;
            region->used += total;
            *(int64_t*)(void*)block = SEEN_RC_HEADER_REGION;
            return block + 8;
        }
    }
    return seen_value_alloc(bytes, 8);
}

void seen_value_region_cleanup(void* payload, void (*destroy_fields)(int64_t)) {
    if (!payload || !destroy_fields) return;
    SeenRouteRegion* region = seen_route_owner_unpooled(payload);
    if (region) seen_route_value_finalizer(region, payload, destroy_fields);
}

/* Ordinary owning drop defers regional graph nodes to their owning region.
 * The callback performs direct field/element cleanup; its child drops queue
 * regional children through this same entry point instead of recursing. */
bool seen_region_defer_drop(void* payload, void (*destroy_owned)(int64_t)) {
    if (!payload || !destroy_owned) return false;
    if (seen_route_immediate_cleanup_depth_tls) return false;
    SeenRouteRegion* region = seen_route_owner(payload);
    if (!region || region == seen_route_chain_cleanup_tls) return false;
    seen_route_value_finalizer(region, payload, destroy_owned);
    return true;
}

// A nullable Option box returned by a native Map get holds a borrowed value
// pointer. The compiler owns that box on drop; retain the payload so the
// box's destructor balances the map's stored ownership.
void seen_nullable_box_retain(int64_t box) {
    if (!box) return;
    unsigned char tag = *(unsigned char*)(uintptr_t)box;
    if (!tag) return;
    int64_t payload = *(int64_t*)((uintptr_t)box + 8);
    if (payload) seen_value_retain((void*)(uintptr_t)payload);
}

void seen_value_retain(void* payload) {
    if (!payload) return;
    int64_t* count = (int64_t*)payload - 1;
    int64_t current = __atomic_load_n(count, __ATOMIC_RELAXED);
    if (current == SEEN_RC_HEADER_STATIC || current == SEEN_RC_HEADER_REGION) return;
    if (current <= 0 || current == INT64_MAX) {
        fprintf(stderr, "immutable value reference count is invalid\n");
        abort();
    }
    int64_t previous = __atomic_fetch_add(count, 1, __ATOMIC_RELAXED);
    if (previous <= 0 || previous == INT64_MAX) {
        fprintf(stderr, "immutable value reference count overflow\n");
        abort();
    }
}

/* True only for the last heap reference: generated code then destroys the
 * fields before releasing the allocation with seen_value_free. As for String,
 * count 1 is the uncontended fast path and needs no atomic decrement. */
bool seen_value_release(void* payload) {
    if (!payload) return false;
    int64_t* count = (int64_t*)payload - 1;
    int64_t current = __atomic_load_n(count, __ATOMIC_ACQUIRE);
    if (current == SEEN_RC_HEADER_STATIC || current == SEEN_RC_HEADER_REGION) return false;
    if (current <= 0) {
        fprintf(stderr, "immutable value reference count is invalid\n");
        abort();
    }
    if (current == 1) { *count = 0; return true; }
    return __atomic_fetch_sub(count, 1, __ATOMIC_ACQ_REL) == 1;
}

void seen_value_free(void* payload, int64_t bytes, int64_t alignment) {
    if (!payload) return;
    if (alignment < 8) alignment = 8;
    void* raw = (char*)payload - alignment;
    if (seen_route_owner_unpooled(raw)) return;
    int64_t total = (bytes + alignment + alignment - 1) & ~(alignment - 1);
    if (alignment <= 16) seen_pool_free(raw, total);
    else seen_aligned_buffer_free(raw, total, alignment);
}


static void seen_oom_abort(const char* context, int64_t size) {
    if (!context) context = "allocation";
    fprintf(stderr,
        "Seen allocation failure in %s requesting %lld bytes (limit=%lld used=%lld peak=%lld failures=%lld)\n",
        context, (long long)size, (long long)seen_memory_limit_bytes(),
        (long long)seen_memory_used_bytes(),
        (long long)seen_memory_peak_bytes(),
        (long long)seen_memory_allocation_failures());
    seen_runtime_print_backtrace();
    seen_allocation_failure_exit();
}

// Debug counters (guarded behind SEEN_RUNTIME_DEBUG env var)
#ifdef SEEN_RUNTIME_DEBUG_COUNTERS
static long g_substring_count = 0;
static long g_concat_count = 0;
static long g_length_count = 0;
static long g_contains_count = 0;

void seen_debug_print_counters(void) {
    fprintf(stderr, "[RUNTIME DEBUG] substring=%ld concat=%ld length=%ld contains=%ld\n",
            g_substring_count, g_concat_count, g_length_count, g_contains_count);
}
#else
void seen_debug_print_counters(void) {}
#endif

void seen_runtime_init(int argc, char** argv) {
#if !defined(_WIN32)
    if (pthread_once(&seen_allocator_fork_once,
                      seen_allocator_register_fork_handlers) != 0) abort();
#endif
    g_argc = argc;
    g_argv = argv;
    seen_deterministic_capture_inputs_once(argc, argv);
    // Generated C and LLVM entry points call seen_runtime_init directly; they
    // do not use the optional SEEN_RUNTIME_MAIN wrapper below.  Enforce the
    // bounded launch contract here so malformed deterministic inputs can
    // never reach Seen user code through those normal entry points.
    if (seen_deterministic_runtime_status() < 0) {
        fprintf(stderr,
            "error: core.004e.invalid: deterministic runtime inputs are invalid or exceed their bounds\n");
        fflush(stderr);
        exit(70);
    }
    // Memory policy is read only after a valid snapshot exists. Deterministic
    // programs therefore never perform a second ambient-environment read.
    seen_memory_init_from_env_once();
#if !defined(_WIN32) && !defined(__ANDROID__)
    seen_runtime_reserve_backtrace();
#endif
}

// ============================================================================
// Panic Functions (for --panic-on-overflow and other runtime checks)
// ============================================================================

// Called when integer overflow is detected (with --panic-on-overflow flag)
void seen_panic_overflow(const char* op, int64_t left, int64_t right) {
    fprintf(stderr, "PANIC: Integer overflow in %s: %lld %s %lld\n",
            op, (long long)left, op, (long long)right);
    abort();
}

static char* seen_runtime_alloc_chars(int64_t len, const char* context) {
    if (len < 0 || len >= INT64_MAX) {
        seen_oom_abort(context, len);
    }
    char* data = (char*)seen_value_try_malloc(len + 1);
    if (!data) {
        seen_oom_abort(context, len + 1);
    }
    return data;
}

// ============================================================================
// Value-semantics strings (docs/design/safety-ergonomics.md E6, item I6)
// ============================================================================
// The main function of a program built with automatic drop sets
// seen_string_rc_mode: 1 for counted strings, 2 for counted strings whose
// short texts are held inline (seen_runtime.h). Every other program keeps
// zero and the old string layout, so nothing below changes its behaviour. In rc mode the
// word in front of a string's data is its header (SEEN_RC_HEADER_* in
// seen_runtime.h, or a heap reference count >= 1).
// A heap string is one pool block of exactly len + 9 bytes (header, bytes,
// NUL), so a release gives it back from the length alone. Empty strings are
// never heap allocated: len == 0 means "nothing to count" everywhere.
// The count is atomic because String is Share (semantic_registry.seen): a
// copy may be made or dropped on another thread. A release that reads 1
// owns the only copy and frees without an atomic read-modify-write.
SEEN_WEAK int32_t seen_string_rc_mode = 0;
// A non-owning view into a buffer someone else owns (StringBuilder.view())
// carries SEEN_RC_HEADER_VIEW in front of its bytes. Retain and release skip
// it like a literal; a consumer that keeps a view (binding, field, return)
// gets an owned copy from seen_str_own_view, so a stored view can never
// outlive the buffer. The checker treats view() as a borrow of its owner.

typedef struct {
    int64_t header;
    char data[8];
} SeenStaticStringStorage;

static SeenStaticStringStorage seen_string_empty_storage = {
    SEEN_RC_HEADER_STATIC, { 0 } };

#define SEEN_STATIC_STRING(name, text) \
    static const struct { int64_t header; char data[sizeof(text)]; } name = \
        { SEEN_RC_HEADER_STATIC, text }

static inline int seen_string_rc_active(void) {
    return seen_string_rc_mode != 0;
}

static char* seen_string_rc_alloc(int64_t len, const char* context) {
    if (len < 0 || len > INT64_MAX - 9) {
        seen_oom_abort(context, len);
    }
    if (len == 0) return seen_string_empty_storage.data;
    /* Strings copy implicitly and may leave a region without retaining its
     * unique owners. Their counted buffers therefore have heap lifetimes. */
    SeenRouteRegion* saved = seen_route_target_tls;
    seen_route_target_tls = NULL;
    char* block;
    if (__builtin_expect(seen_allocation_observer != NULL, 0)) {
        /* An allocation owner learns that this block is a counted String
         * (kind 3): it never frees one its release finds still counted. */
        seen_allocation_observer_nested++;
        block = (char*)seen_pool_alloc(len + 9);
        seen_allocation_observer_nested--;
        if (block) seen_allocation_observe(1, 0, block, len + 9, 3);
    } else {
        block = (char*)seen_pool_alloc(len + 9);
    }
    seen_route_target_tls = saved;
    if (!block) {
        seen_oom_abort(context, len + 9);
    }
    *(int64_t*)block = 1;
    return block + 8;
}

// Whether a new string of `len` bytes is held inline. Only programs with
// automatic drop do: elsewhere C and Seen code may free a string's bytes.
static inline bool seen_string_fits_inline(int64_t len) {
#ifdef SEEN_STRING_INLINE
    return len > 0 && len <= SEEN_STRING_INLINE_MAX && seen_string_rc_mode == 2;
#else
    (void)len;
    return false;
#endif
}

// Scratch words of a string being produced. A producer opens a buffer of
// exactly `len` bytes, writes them and a NUL, and closes it: a short string
// is written here and becomes inline, any other gets its own allocation.
typedef union {
    char bytes[16];
    SeenStringWords words;
} SeenStringShort;

static inline SeenString seen_string_close(SeenStringShort* small, char* data,
    int64_t len) {
    if (data != small->bytes) return seen_str_make(data, len);
    SeenStringWords words = small->words;
    words.last |= (uint64_t)(0x80 | len) << 56;
    SeenString result;
    memcpy(&result, &words, sizeof(result));
    return result;
}

// Give back the buffer of a string whose last copy was dropped.
void seen_str_free_buffer(char* data, int64_t len) {
    if (!data || len <= 0) return;
    int64_t* header = (int64_t*)(void*)(data - 8);
    if (*header < 0) return;
    seen_pool_free(header, len + 9);
}

// Copy: one relaxed increment; static and region strings are free.
void seen_str_retain(SeenString s) {
    if (seen_str_is_inline(s)) return;
    if (seen_str_len(s) <= 0 || !seen_str_ptr(&s)) return;
    int64_t* header = (int64_t*)(void*)(seen_str_ptr(&s) - 8);
    if (__atomic_load_n(header, __ATOMIC_RELAXED) > 0) {
        __atomic_fetch_add(header, 1, __ATOMIC_RELAXED);
    }
}

// Drop: a count of 1 is the only copy, so no other thread can touch the
// header and the free needs no atomic update.
void seen_str_release(SeenString s) {
    if (seen_str_is_inline(s)) return;
    if (seen_str_len(s) <= 0 || !seen_str_ptr(&s)) return;
    int64_t* header = (int64_t*)(void*)(seen_str_ptr(&s) - 8);
    int64_t count = __atomic_load_n(header, __ATOMIC_ACQUIRE);
    if (count == 1 ||
        (count > 1 && __atomic_fetch_sub(header, 1, __ATOMIC_ACQ_REL) == 1)) {
        seen_pool_free(header, seen_str_len(s) + 9);
    }
}

// The owned copy a consumer stores in place of a view (count 1).
SeenString seen_str_own_view(SeenString s) {
    if (seen_str_is_inline(s)) return s;
    if (seen_str_len(s) <= 0 || !seen_str_ptr(&s)) {
        SeenString empty = { 0, seen_string_empty_storage.data };
        return empty;
    }
    if (seen_string_fits_inline(seen_str_len(s)))
        return seen_str_make_inline(seen_str_ptr(&s), seen_str_len(s));
    char* data = seen_string_rc_alloc(seen_str_len(s), "seen_str_own_view");
    memcpy(data, seen_str_ptr(&s), (size_t)seen_str_len(s));
    data[seen_str_len(s)] = 0;
    SeenString owned = { seen_str_len(s), data };
    return owned;
}

// An owner of a byte buffer that hands out views reserves 8 bytes in front
// of the bytes and marks them here once (the marker scheme of the header
// table above; no per-view cost).
void seen_str_mark_view_buffer(char* data) {
    if (!data) return;
    *(int64_t*)(void*)(data - 8) = SEEN_RC_HEADER_VIEW;
}

// Copy for a consumer that keeps a string: a retain, or a copy of a view.
SeenString seen_str_take(SeenString s) {
    if (seen_str_is_inline(s) || seen_str_len(s) <= 0 || !seen_str_ptr(&s)) return s;
    int64_t header = __atomic_load_n((int64_t*)(void*)(seen_str_ptr(&s) - 8),
        __ATOMIC_RELAXED);
    if (header == SEEN_RC_HEADER_VIEW || header == SEEN_RC_HEADER_REGION)
        return seen_str_own_view(s);
    seen_str_retain(s);
    return s;
}

/* Transfer one existing count; promote only a borrowed view or an explicit
 * regional String capability whose storage cannot follow that count. */
SeenString seen_str_transfer_owned(SeenString s) {
    if (seen_str_is_inline(s) || seen_str_len(s) <= 0 || !seen_str_ptr(&s)) return s;
    int64_t header = __atomic_load_n((int64_t*)(void*)(seen_str_ptr(&s) - 8), __ATOMIC_RELAXED);
    if (header == SEEN_RC_HEADER_VIEW || header == SEEN_RC_HEADER_REGION)
        return seen_str_own_view(s);
    return s;
}

static bool seen_container_try_keep_string(const void* owner, SeenString input,
    SeenString* output, int64_t* requested) {
    (void)owner;
    *output = input;
    if (!seen_string_rc_active() || seen_str_is_inline(input) ||
        seen_str_len(input) <= 0 || !seen_str_ptr(&input)) return true;
    int64_t header = __atomic_load_n((int64_t*)(void*)(seen_str_ptr(&input) - 8),
        __ATOMIC_RELAXED);
    if (header != SEEN_RC_HEADER_VIEW && header != SEEN_RC_HEADER_REGION) {
        seen_str_retain(input);
        return true;
    }
    if (seen_string_fits_inline(seen_str_len(input))) {
        *output = seen_str_make_inline(seen_str_ptr(&input), seen_str_len(input));
        return true;
    }
    if (seen_str_len(input) > INT64_MAX - 9) { *requested = INT64_MAX; return false; }
    *requested = seen_str_len(input) + 9;
    char* block = (char*)seen_try_malloc(*requested);
    if (!block) return false;
    /* Re-reported as a counted String (kind 3), as seen_string_rc_alloc. */
    seen_allocation_observe(1, 0, block, *requested, 3);
    *(int64_t*)block = 1;
    memcpy(block + 8, seen_str_ptr(&input), (size_t)seen_str_len(input));
    block[seen_str_len(input) + 8] = 0;
    *output = seen_str_make(block + 8, seen_str_len(input));
    return true;
}

// Header word of a string, for tests: 0 for an empty string, the header of
// an uncounted string for one held inline. A sequentially
// consistent atomic read, so an optimizer can never reuse an earlier read
// across a retain or release.
__attribute__((noinline)) int64_t seen_str_header(SeenString s) {
    if (seen_str_is_inline(s)) return SEEN_RC_HEADER_STATIC;
    if (seen_str_len(s) <= 0 || !seen_str_ptr(&s)) return 0;
    return __atomic_load_n((int64_t*)(void*)(seen_str_ptr(&s) - 8), __ATOMIC_SEQ_CST);
}

// Called first in main by a program built with automatic drop.
void seen_string_rc_enable(void) {
    seen_string_rc_mode = 1;
}

// The same for a program whose code reads inline strings.
void seen_string_inline_enable(void) {
    seen_string_rc_mode = 2;
}

int32_t seen_str_rc_mode_active(void) {
    return seen_string_rc_mode != 0;
}

// A runtime function returns one of its inputs unchanged: in rc mode the
// caller receives a new copy.
static inline SeenString seen_string_return_input(SeenString s) {
    if (seen_string_rc_active()) s = seen_str_take(s);
    return s;
}

static char* seen_runtime_alloc_pool_chars(int64_t len, const char* context) {
    if (seen_string_rc_active()) return seen_string_rc_alloc(len, context);
    if (len < 0 || len >= INT64_MAX) {
        seen_oom_abort(context, len);
    }
    char* data = (char*)seen_pool_alloc(len + 1);
    if (!data) {
        seen_oom_abort(context, len + 1);
    }
    return data;
}

/* Both helpers leave region-owned pointers alone, budget included: the
 * region releases them, and their chunk's charge, when it ends. */
static void seen_runtime_free_budgeted(void* ptr, int64_t size) {
    if (!ptr || seen_route_owner(ptr)) return;
    if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
        seen_region_inline_forget_allocation(ptr, size);
    seen_memory_release_reservation(size);
    free(ptr);
}

static void seen_runtime_free_aligned_budgeted(void* ptr, int64_t size,
    int64_t alignment) {
    if (!ptr || seen_route_owner(ptr)) return;
    if (__builtin_expect(seen_route_external_inline_count_tls != 0, 0))
        seen_region_inline_forget_allocation(ptr, size);
    seen_memory_release_reservation(seen_aligned_accounted_size(size, alignment));
    seen_aligned_free(ptr);
}

/* A tracked slot owns its current Value, not the value present when it was
 * registered. Replacements release their old count at the store boundary.
 * One node per actual slot prevents repeated assignments or imported aliases
 * from scheduling duplicate releases. Nodes never follow regional routing. */
typedef struct SeenValueGlobalSlot {
    struct SeenValueGlobalSlot* next;
    void* slot;
    void (*drop_slot)(int64_t);
} SeenValueGlobalSlot;

static SeenValueGlobalSlot* seen_value_process_globals;
static _Thread_local SeenValueGlobalSlot* seen_value_thread_globals;
static int seen_value_global_exit_ready;
#ifdef _WIN32
static DWORD seen_value_global_exit_key = FLS_OUT_OF_INDEXES;
#else
static pthread_key_t seen_value_global_exit_key;
#endif

static void seen_value_drop_global_slots(SeenValueGlobalSlot* nodes) {
    while (nodes) {
        SeenValueGlobalSlot* next = nodes->next;
        nodes->drop_slot((int64_t)(intptr_t)nodes->slot);
        seen_runtime_free_budgeted(nodes, (int64_t)sizeof(*nodes));
        nodes = next;
    }
}

static void seen_value_drop_thread_globals(void) {
    SeenValueGlobalSlot* nodes = seen_value_thread_globals;
    seen_value_thread_globals = NULL;
    seen_value_drop_global_slots(nodes);
}

#ifdef _WIN32
static VOID CALLBACK seen_value_global_thread_exit(PVOID ignored) {
#else
static void seen_value_global_thread_exit(void* ignored) {
#endif
    (void)ignored;
    seen_value_drop_thread_globals();
}

static void seen_value_global_process_exit(void) {
    /* C exit does not run the main thread's POSIX key destructors. */
    seen_value_drop_thread_globals();
    SeenValueGlobalSlot* nodes;
    {
        SEEN_ALLOCATOR_SCOPE();
        nodes = seen_value_process_globals;
        seen_value_process_globals = NULL;
    }
    seen_value_drop_global_slots(nodes);
}

/* The allocator guard serializes registration/initialization on every
 * platform; it is recursive when the budgeted node allocation enters it. */
void seen_value_track_global(void* slot, void (*drop_slot)(int64_t),
    int64_t thread_local_slot) {
    if (!slot || !drop_slot) return;
    SEEN_ALLOCATOR_SCOPE();
    if (!seen_value_global_exit_ready) {
#ifdef _WIN32
        seen_value_global_exit_key = FlsAlloc(seen_value_global_thread_exit);
        if (seen_value_global_exit_key == FLS_OUT_OF_INDEXES) {
#else
        if (pthread_key_create(&seen_value_global_exit_key,
                seen_value_global_thread_exit) != 0) {
#endif
            fputs("Seen cannot register Value thread-global finalization\n", stderr);
            abort();
        }
        if (atexit(seen_value_global_process_exit) != 0) {
            fputs("Seen cannot register Value process-global finalization\n", stderr);
            abort();
        }
        seen_value_global_exit_ready = 1;
    }
    SeenValueGlobalSlot** head = thread_local_slot
        ? &seen_value_thread_globals : &seen_value_process_globals;
    for (SeenValueGlobalSlot* node = *head; node; node = node->next) {
        /* The slot's source type is invariant. Its first callback remains
         * valid even if an importing module supplies an equivalent symbol. */
        if (node->slot == slot) return;
    }
    SeenValueGlobalSlot* node = seen_try_malloc((int64_t)sizeof(*node));
    if (!node) seen_oom_abort("Value global finalizer", (int64_t)sizeof(*node));
    node->slot = slot;
    node->drop_slot = drop_slot;
    node->next = *head;
    *head = node;
    if (thread_local_slot) {
#ifdef _WIN32
        if (!FlsSetValue(seen_value_global_exit_key, (void*)(uintptr_t)1)) {
#else
        if (pthread_setspecific(seen_value_global_exit_key,
                (void*)(uintptr_t)1) != 0) {
#endif
            fputs("Seen cannot track Value thread-global finalization\n", stderr);
            abort();
        }
    }
}

static char* seen_runtime_cstring(SeenString s, const char* context) {
    /* Short-lived native adapter: always on the heap, never region-routed. */
    if (seen_str_len(s) < 0 || seen_str_len(s) >= INT64_MAX) seen_oom_abort(context, seen_str_len(s));
    char* data = (char*)seen_try_malloc(seen_str_len(s) + 1);
    if (!data) seen_oom_abort(context, seen_str_len(s) + 1);
    if (seen_str_len(s) > 0) {
        memcpy(data, seen_str_ptr(&s), (size_t)seen_str_len(s));
    }
    data[seen_str_len(s)] = 0;
    return data;
}

// Native C-string adapters are short-lived system-heap allocations. Releasing
// them must retire both the physical buffer and its exact Seen memory-budget
// charge; routing them through the small-object pool would leave recyclable
// reserve behind after otherwise allocation-neutral runtime calls.
static void seen_runtime_cstring_free(char* value, SeenString source) {
    if (!value) return;
    if (seen_str_len(source) < 0 || seen_str_len(source) >= INT64_MAX) {
        fprintf(stderr, "seen_runtime_cstring_free: invalid source length\n");
        abort();
    }
    seen_runtime_free_budgeted(value, seen_str_len(source) + 1);
}

static char* seen_string_alloc_chars(int64_t len, const char* context) {
    if (seen_string_rc_active()) return seen_string_rc_alloc(len, context);
    return seen_runtime_alloc_chars(len, context);
}

static inline char* seen_string_open(SeenStringShort* small, int64_t len,
    const char* context) {
    if (seen_string_fits_inline(len)) return small->bytes;
    return seen_string_alloc_chars(len, context);
}

static inline char* seen_string_open_pool(SeenStringShort* small, int64_t len,
    const char* context) {
    if (seen_string_fits_inline(len)) return small->bytes;
    return seen_runtime_alloc_pool_chars(len, context);
}

// A producer allocated `allocated` bytes and wrote `len`: in rc mode a heap
// string must be exactly len + 9 bytes, so a shorter result is moved into
// an exact block.
static SeenString seen_string_owned_result(char* data, int64_t allocated,
    int64_t len, const char* context) {
    SeenString result = { len, data };
    if (seen_string_fits_inline(len)) {
        result = seen_str_make_inline(data, len);
        seen_str_free_buffer(data, allocated);
        return result;
    }
    if (!seen_string_rc_active() || len == allocated || allocated <= 0) {
        return result;
    }
    char* exact = seen_string_rc_alloc(len, context);
    if (len > 0) memcpy(exact, data, (size_t)len);
    exact[len] = 0;
    seen_str_free_buffer(data, allocated);
    result = seen_str_make(exact, len);
    return result;
}

static SeenString seen_runtime_copy_string_slice(const char* src, int64_t len,
    const char* context) {
    SeenStringShort small = { { 0 } };
    char* data = seen_string_open(&small, len, context);
    if (len > 0) {
        memcpy(data, src, (size_t)len);
    }
    data[len] = 0;
    return seen_string_close(&small, data, len);
}

// A copy of C memory handed to Seen code as an owned String: with string
// counting active it carries the count word in front of its bytes, as
// every owned String must (seen_str_copy's bare buffer has none).
SeenString seen_str_owned_cstr(const char* s, const char* context) {
    if (!s) s = "";
    return seen_runtime_copy_string_slice(s, (int64_t)strlen(s), context);
}

// ============================================================================
// File I/O Primitive Functions (used by Seen stdlib io.file)
// ============================================================================

// Open file and return file descriptor (or -1 on error)
int64_t __OpenFile(SeenString path, SeenString mode) {
    char* cpath = seen_runtime_cstring(path, "__OpenFile path");
    char* cmode = seen_runtime_cstring(mode, "__OpenFile mode");

    FILE* f = fopen(cpath, cmode);
    seen_runtime_cstring_free(cpath, path);
    seen_runtime_cstring_free(cmode, mode);

    if (!f) {
        return -1;
    }
    return (int64_t)(intptr_t)f;
}

// Read entire file content
SeenString __ReadFile(int64_t fd) {
    FILE* f = (FILE*)(intptr_t)fd;
    if (!f) {
        SeenString empty = { 0, "" };
        return empty;
    }

    // Get the current position and file size without allowing a failed seek to
    // turn into a negative (and then enormous) allocation request.
    long cur = ftell(f);
    if (cur < 0 || fseek(f, 0, SEEK_END) != 0) {
        SeenString empty = { 0, "" };
        return empty;
    }
    long size = ftell(f);
    if (size < cur || fseek(f, cur, SEEK_SET) != 0) {
        SeenString empty = { 0, "" };
        return empty;
    }

    // For full file read, read from current position
    long remaining = size - cur;
    char* data = seen_string_alloc_chars((int64_t)remaining, "__ReadFile");
    size_t read = fread(data, 1, remaining, f);
    data[read] = 0;

    return seen_string_owned_result(data, (int64_t)remaining, (int64_t)read,
        "__ReadFile");
}

static SeenArray* seen_arr_new_i64_capacity(int64_t capacity) {
    if (capacity < 0 || capacity > INT64_MAX / (int64_t)sizeof(int64_t)) {
        seen_oom_abort("Array<Int> byte read capacity", capacity);
    }
    SeenArray* arr = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!arr) seen_oom_abort("Array<Int> byte read header", sizeof(SeenArray));
    arr->len = 0;
    arr->cap = capacity;
    arr->element_size = sizeof(int64_t);
    if (capacity <= 0) {
        arr->data = NULL;
        return arr;
    }
    size_t bytes = (size_t)capacity * sizeof(int64_t);
    arr->data = seen_owner_try_alloc(arr, (int64_t)bytes, 32);
    if (!arr->data) seen_oom_abort("Array<Int> byte read data", (int64_t)bytes);
    return arr;
}

static SeenArray* seen_read_file_bytes_sized(FILE* f, int64_t size) {
    SeenArray* arr = seen_arr_new_i64_capacity(size);
    if (!f || size <= 0) return arr;

    size_t chunk_capacity = (size_t)(size < 65536 ? size : 65536);
    unsigned char* chunk = (unsigned char*)seen_try_malloc((int64_t)chunk_capacity);
    if (!chunk) seen_oom_abort("__ReadFileBytes chunk", (int64_t)chunk_capacity);
    int64_t* data = (int64_t*)arr->data;
    int64_t total = 0;
    while (total < size) {
        size_t want = (size_t)((size - total) < (int64_t)chunk_capacity
            ? (size - total)
            : (int64_t)chunk_capacity);
        size_t got = fread(chunk, 1, want, f);
        if (got == 0) {
            break;
        }
        for (size_t i = 0; i < got; i++) {
            data[total + (int64_t)i] = (int64_t)chunk[i];
        }
        total += (int64_t)got;
        if (got < want) {
            break;
        }
    }
    seen_memory_release_bytes((int64_t)chunk_capacity);
    free(chunk);
    arr->len = total;
    return arr;
}

static SeenArray* seen_read_file_bytes_from_stream(FILE* f, int64_t size) {
    if (!f) return seen_arr_new_i64_capacity(0);
    if (size >= 0) {
        return seen_read_file_bytes_sized(f, size);
    }

    SeenArray* arr = seen_arr_new_i64_capacity(0);
    int c;
    while ((c = fgetc(f)) != EOF) {
        seen_arr_push_i64(arr, (int64_t)(unsigned char)c);
    }
    return arr;
}

// Read bytes from an open file descriptor
SeenArray* __ReadFileBytes(int64_t fd, int64_t size) {
    FILE* f = (FILE*)(intptr_t)fd;
    return seen_read_file_bytes_from_stream(f, size);
}

// Move an open file descriptor to an absolute byte offset.
bool seen_file_seek(int64_t fd, int64_t offset) {
    FILE* f = (FILE*)(intptr_t)fd;
    if (!f || offset < 0) return false;
    return fseek(f, (long)offset, SEEK_SET) == 0;
}

bool __FileSeek(int64_t fd, int64_t offset) {
    return seen_file_seek(fd, offset);
}

// Compatibility helper for older code that declared __ReadFileBytes(path).
SeenArray* __ReadFileBytesPath(SeenString path) {
    char* cpath = seen_runtime_cstring(path, "__ReadFileBytesPath path");

    FILE* f = fopen(cpath, "rb");
    seen_runtime_cstring_free(cpath, path);

    SeenArray* arr = seen_read_file_bytes_from_stream(f, -1);
    if (f) fclose(f);
    return arr;
}

// Write string to file
int64_t __WriteFile(int64_t fd, SeenString content) {
    FILE* f = (FILE*)(intptr_t)fd;
    if (!f) return -1;

    size_t written = fwrite(seen_str_ptr(&content), 1, seen_str_len(content), f);
    return (int64_t)written;
}

// Write bytes to file
int64_t __WriteFileBytes(int64_t fd, SeenArray* bytes) {
    FILE* f = (FILE*)(intptr_t)fd;
    if (!f) return -1;
    if (!bytes) return -1;

    for (int64_t i = 0; i < bytes->len; i++) {
        int64_t val = seen_arr_get_i64(bytes, i);
        fputc((int)(val & 0xff), f);
    }
    return bytes->len;
}

// Close file
int64_t __CloseFile(int64_t fd) {
    FILE* f = (FILE*)(intptr_t)fd;
    if (!f) return -1;
    return fclose(f);
}

// Get file size
int64_t __FileSize(int64_t fd) {
    FILE* f = (FILE*)(intptr_t)fd;
    if (!f) return -1;

    long cur = ftell(f);
    if (cur < 0 || fseek(f, 0, SEEK_END) != 0) return -1;
    long size = ftell(f);
    if (size < 0 || fseek(f, cur, SEEK_SET) != 0) return -1;
    return (int64_t)size;
}

// Get file error message (empty if no error)
SeenString __FileError(int64_t fd) {
    FILE* f = (FILE*)(intptr_t)fd;
    if (!f || ferror(f)) {
        return seen_str_owned_cstr(strerror(errno), "strerror");
    }
    SeenString empty = { 0, "" };
    return empty;
}

// Check if file exists
bool __FileExists(SeenString path) {
    char* cpath = seen_runtime_cstring(path, "__FileExists path");

    FILE* f = fopen(cpath, "r");
    seen_runtime_cstring_free(cpath, path);
    if (f) {
        fclose(f);
        return true;
    }
    return false;
}

// Delete file
bool __DeleteFile(SeenString path) {
    char* cpath = seen_runtime_cstring(path, "__DeleteFile path");

    // Do not call C remove(3) here. Seen modules export unqualified function
    // names, and env.remove can therefore interpose the libc symbol at link
    // time with an incompatible SeenString ABI.
#ifdef _WIN32
    int result = _unlink(cpath);
#else
    int result = unlink(cpath);
#endif
    seen_runtime_cstring_free(cpath, path);
    return result == 0;
}

// Create directory
bool __CreateDirectory(SeenString path) {
    char* cpath = seen_runtime_cstring(path, "__CreateDirectory path");

#ifdef _WIN32
    int result = _mkdir(cpath);
#else
    int result = mkdir(cpath, 0755);
#endif
    seen_runtime_cstring_free(cpath, path);
    return result == 0;
}

// ============================================================================
// Process Primitive Functions (used by Seen stdlib process.process)
// ============================================================================

// Result type for command execution (matches Seen's CommandResult data type)
typedef struct {
    bool success;
    SeenString output;
} SeenCommandResult;

static int64_t seen_execute_exact_request_frame(SeenString frame,
    bool* handled);

#ifdef _WIN32
static wchar_t* seen_win32_utf8_to_wide(const char* text, size_t length,
    const char* context) {
    if (!text || length == 0 || length > INT_MAX ||
        memchr(text, '\0', length) != NULL) {
        return NULL;
    }
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text,
        (int)length, NULL, 0);
    if (needed <= 0) return NULL;
    wchar_t* wide = (wchar_t*)seen_try_malloc(
        ((int64_t)needed + 1) * (int64_t)sizeof(wchar_t));
    if (!wide) {
        seen_oom_abort(context, ((int64_t)needed + 1) *
            (int64_t)sizeof(wchar_t));
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text,
            (int)length, wide, needed) != needed) {
        seen_runtime_free_budgeted(wide,
            ((int64_t)needed + 1) * (int64_t)sizeof(wchar_t));
        return NULL;
    }
    wide[needed] = L'\0';
    return wide;
}

/* Releases a seen_win32_utf8_to_wide result and its budget charge. The input
 * had no NUL byte, so the terminator is the only wide NUL in the buffer. */
static void seen_win32_wide_free(wchar_t* wide) {
    if (!wide) return;
    seen_runtime_free_budgeted(wide,
        ((int64_t)wcslen(wide) + 1) * (int64_t)sizeof(wchar_t));
}

static int64_t seen_execute_program_request_wide(const wchar_t* path,
    const wchar_t* request_path) {
    if (!path || !request_path || path[0] == L'\0' ||
        request_path[0] == L'\0') {
        return 127;
    }
    const wchar_t* argv[] = {path, L"--request", request_path, NULL};
    intptr_t status = _wspawnv(_P_WAIT, path, argv);
    if (status == -1) return 127;
    return (int64_t)status;
}
#endif

// Atomically replace destination with source. Callers create source beside the
// destination, so both platforms perform a single same-filesystem rename.
bool seen_replace_file(SeenString source, SeenString destination) {
#ifdef _WIN32
    wchar_t* wide_source = seen_win32_utf8_to_wide(seen_str_ptr(&source),
        (size_t)seen_str_len(source), "seen_replace_file source");
    wchar_t* wide_destination = seen_win32_utf8_to_wide(seen_str_ptr(&destination),
        (size_t)seen_str_len(destination), "seen_replace_file destination");
    if (!wide_source || !wide_destination) {
        seen_win32_wide_free(wide_source);
        seen_win32_wide_free(wide_destination);
        return false;
    }
    BOOL replaced = MoveFileExW(wide_source, wide_destination,
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    seen_win32_wide_free(wide_source);
    seen_win32_wide_free(wide_destination);
    return replaced != 0;
#else
    char* csource = seen_runtime_cstring(source, "seen_replace_file source");
    char* cdestination = seen_runtime_cstring(destination,
        "seen_replace_file destination");
    int status = rename(csource, cdestination);
    seen_runtime_cstring_free(csource, source);
    seen_runtime_cstring_free(cdestination, destination);
    return status == 0;
#endif
}

// Execute program by path and return exit code.
#ifdef _WIN32
int64_t __ExecuteProgram(SeenString path) {
    bool handled = false;
    int64_t exact_status = seen_execute_exact_request_frame(path, &handled);
    if (handled) return exact_status;
    char* cpath = seen_runtime_cstring(path, "__ExecuteProgram path");

    int status = system(cpath);
    seen_runtime_cstring_free(cpath, path);
    return (int64_t)status;
}
#else
// Uses posix_spawn via /bin/sh -c (like system(3) but available on all Apple platforms).
extern char **environ;
int64_t __ExecuteProgram(SeenString path) {
    bool handled = false;
    int64_t exact_status = seen_execute_exact_request_frame(path, &handled);
    if (handled) return exact_status;
    char* cpath = seen_runtime_cstring(path, "__ExecuteProgram path");

#if defined(__ANDROID__)
    int status = system(cpath);
    seen_runtime_cstring_free(cpath, path);
    return (int64_t)status;
#else

    pid_t pid;
    char *argv[] = {"/bin/sh", "-c", cpath, NULL};
    int err = posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ);
    if (err != 0) {
        seen_runtime_cstring_free(cpath, path);
        return 127;
    }

    int status = 0;
    waitpid(pid, &status, 0);
    seen_runtime_cstring_free(cpath, path);

    if (WIFEXITED(status)) return (int64_t)WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return (int64_t)(128 + WTERMSIG(status));
    return -1;
#endif
}
#endif

// Execute a helper without a shell. The helper receives exactly
// "--request <request_path>" so arbitrary user package arguments remain in a
// length-prefixed request file instead of being reinterpreted by cmd.exe or a
// POSIX shell.
int64_t __ExecuteProgramRequest(SeenString path, SeenString request_path) {
#ifdef _WIN32
    wchar_t* wide_path = seen_win32_utf8_to_wide(seen_str_ptr(&path), (size_t)seen_str_len(path),
        "__ExecuteProgramRequest path");
    wchar_t* wide_request = seen_win32_utf8_to_wide(seen_str_ptr(&request_path),
        (size_t)seen_str_len(request_path), "__ExecuteProgramRequest request path");
    if (!wide_path || !wide_request) {
        seen_win32_wide_free(wide_path);
        seen_win32_wide_free(wide_request);
        return 127;
    }
    int64_t status = seen_execute_program_request_wide(wide_path,
        wide_request);
    seen_win32_wide_free(wide_path);
    seen_win32_wide_free(wide_request);
    return status;
#else
    char* cpath = seen_runtime_cstring(path, "__ExecuteProgramRequest path");
    char* crequest = seen_runtime_cstring(request_path,
        "__ExecuteProgramRequest request path");
    if (!cpath || !crequest) {
        seen_runtime_cstring_free(cpath, path);
        seen_runtime_cstring_free(crequest, request_path);
        return 127;
    }

    pid_t pid;
    char* argv[] = {cpath, "--request", crequest, NULL};
    int err = posix_spawn(&pid, cpath, NULL, NULL, argv, environ);
    seen_runtime_cstring_free(cpath, path);
    seen_runtime_cstring_free(crequest, request_path);
    if (err != 0) return 127;

    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) return 127;
    if (WIFEXITED(status)) return (int64_t)WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return (int64_t)(128 + WTERMSIG(status));
    return 127;
#endif
}

// Return the absolute path of the running Seen executable. Package-helper
// discovery uses this instead of PATH so a different executable cannot be
// substituted ahead of the version-coupled sibling shipped with Seen.
SeenString __CurrentExecutablePath(void) {
#ifdef _WIN32
    wchar_t wide_path[32768];
    DWORD wide_len = GetModuleFileNameW(NULL, wide_path,
        (DWORD)(sizeof(wide_path) / sizeof(wide_path[0])));
    if (wide_len == 0 || wide_len >=
        (DWORD)(sizeof(wide_path) / sizeof(wide_path[0]))) {
        SeenString empty = {0, ""};
        return empty;
    }
    int utf8_len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        wide_path, (int)wide_len, NULL, 0, NULL, NULL);
    if (utf8_len <= 0) {
        SeenString empty = {0, ""};
        return empty;
    }
    char* utf8 = (char*)seen_try_malloc((int64_t)utf8_len + 1);
    if (!utf8) seen_oom_abort("__CurrentExecutablePath", utf8_len + 1);
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_path,
            (int)wide_len, utf8, utf8_len, NULL, NULL) != utf8_len) {
        seen_runtime_free_budgeted(utf8, (int64_t)utf8_len + 1);
        SeenString empty = {0, ""};
        return empty;
    }
    utf8[utf8_len] = '\0';
    /* Owned by Seen code: copy into the active string layout. */
    SeenString result = seen_runtime_copy_string_slice(utf8,
        (int64_t)utf8_len, "__CurrentExecutablePath");
    seen_runtime_free_budgeted(utf8, (int64_t)utf8_len + 1);
    return result;
#elif defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(NULL, &size);
    if (size == 0) {
        SeenString empty = {0, ""};
        return empty;
    }
    char* raw = (char*)seen_try_malloc((int64_t)size);
    if (!raw) seen_oom_abort("__CurrentExecutablePath", size);
    int64_t raw_size = (int64_t)size;
    if (_NSGetExecutablePath(raw, &size) != 0) {
        seen_runtime_free_budgeted(raw, raw_size);
        SeenString empty = {0, ""};
        return empty;
    }
    char* resolved = realpath(raw, NULL);
    seen_runtime_free_budgeted(raw, raw_size);
    if (!resolved) {
        SeenString empty = {0, ""};
        return empty;
    }
    SeenString result = seen_str_owned_cstr(resolved, "resolved path");
    free(resolved);
    return result;
#else
    size_t capacity = 1024;
    while (capacity <= 1024 * 1024) {
        char* path_buffer = (char*)seen_try_malloc((int64_t)capacity);
        if (!path_buffer) {
            seen_oom_abort("__CurrentExecutablePath", (int64_t)capacity);
        }
        ssize_t length = readlink("/proc/self/exe", path_buffer,
            capacity - 1);
        if (length >= 0 && (size_t)length < capacity - 1) {
            path_buffer[length] = '\0';
            SeenString result = seen_runtime_copy_string_slice(path_buffer,
                (int64_t)length, "__CurrentExecutablePath");
            seen_runtime_free_budgeted(path_buffer, (int64_t)capacity);
            return result;
        }
        seen_runtime_free_budgeted(path_buffer, (int64_t)capacity);
        if (length < 0) break;
        capacity *= 2;
    }
    SeenString empty = {0, ""};
    return empty;
#endif
}

SeenString __CurrentWorkingDirectory(void) {
#ifdef _WIN32
    DWORD needed = GetCurrentDirectoryW(0, NULL);
    if (needed == 0) {
        SeenString empty = {0, ""};
        return empty;
    }
    int64_t wide_bytes = (int64_t)needed * (int64_t)sizeof(wchar_t);
    wchar_t* wide_path = (wchar_t*)seen_try_malloc(wide_bytes);
    if (!wide_path) {
        seen_oom_abort("__CurrentWorkingDirectory", (int64_t)needed * 2);
    }
    DWORD wide_len = GetCurrentDirectoryW(needed, wide_path);
    if (wide_len == 0 || wide_len >= needed) {
        seen_runtime_free_budgeted(wide_path, wide_bytes);
        SeenString empty = {0, ""};
        return empty;
    }
    int utf8_len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        wide_path, (int)wide_len, NULL, 0, NULL, NULL);
    if (utf8_len <= 0) {
        seen_runtime_free_budgeted(wide_path, wide_bytes);
        SeenString empty = {0, ""};
        return empty;
    }
    char* utf8 = (char*)seen_try_malloc((int64_t)utf8_len + 1);
    if (!utf8) seen_oom_abort("__CurrentWorkingDirectory", utf8_len + 1);
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_path,
            (int)wide_len, utf8, utf8_len, NULL, NULL) != utf8_len) {
        seen_runtime_free_budgeted(wide_path, wide_bytes);
        seen_runtime_free_budgeted(utf8, (int64_t)utf8_len + 1);
        SeenString empty = {0, ""};
        return empty;
    }
    seen_runtime_free_budgeted(wide_path, wide_bytes);
    utf8[utf8_len] = '\0';
    SeenString result = seen_runtime_copy_string_slice(utf8,
        (int64_t)utf8_len, "__CurrentWorkingDirectory");
    seen_runtime_free_budgeted(utf8, (int64_t)utf8_len + 1);
    return result;
#else
    size_t capacity = 1024;
    while (capacity <= 1024 * 1024) {
        char* path_buffer = (char*)seen_try_malloc((int64_t)capacity);
        if (!path_buffer) {
            seen_oom_abort("__CurrentWorkingDirectory", (int64_t)capacity);
        }
        if (getcwd(path_buffer, capacity) != NULL) {
            SeenString result = seen_runtime_copy_string_slice(path_buffer,
                (int64_t)strlen(path_buffer), "__CurrentWorkingDirectory");
            seen_runtime_free_budgeted(path_buffer, (int64_t)capacity);
            return result;
        }
        int error = errno;
        seen_runtime_free_budgeted(path_buffer, (int64_t)capacity);
        if (error != ERANGE) break;
        capacity *= 2;
    }
    SeenString empty = {0, ""};
    return empty;
#endif
}

static bool seen_write_all_fd(int fd, const char* data, size_t length) {
#ifdef _WIN32
    (void)fd;
    (void)data;
    (void)length;
    return false;
#else
    size_t written = 0;
    while (written < length) {
        ssize_t count = write(fd, data + written, length - written);
        if (count < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (count == 0) return false;
        written += (size_t)count;
    }
    return true;
#endif
}

#ifndef _WIN32
static bool seen_posix_is_trusted_shared_temp(const char* path) {
    if (strcmp(path, "/tmp") == 0) return true;
#ifdef __APPLE__
    if (strcmp(path, "/private/tmp") == 0) return true;
#endif
    return false;
}

static bool seen_posix_temp_directory_is_safe(const char* path) {
    if (!path || path[0] != '/') return false;
    size_t length = strlen(path);
    if (length == 0 || length > 4096) return false;
    char normalized[4097];
    memcpy(normalized, path, length + 1);
    while (length > 1 && normalized[length - 1] == '/') {
        normalized[--length] = '\0';
    }
    struct stat link_info;
    struct stat info;
    if (lstat(normalized, &link_info) != 0 || S_ISLNK(link_info.st_mode) ||
        stat(normalized, &info) != 0 || !S_ISDIR(info.st_mode)) {
        return false;
    }
    if (info.st_uid == geteuid() && (info.st_mode & 0022) == 0) {
        return true;
    }
    return (info.st_mode & S_ISVTX) != 0 &&
        seen_posix_is_trusted_shared_temp(normalized);
}
#endif

#ifdef _WIN32
typedef struct {
    SECURITY_ATTRIBUTES attributes;
    SECURITY_DESCRIPTOR descriptor;
    PACL acl;
    TOKEN_USER* token_user;
    DWORD acl_bytes;
    DWORD token_user_bytes;
    HANDLE token;
} SeenWin32PrivateSecurity;

static void seen_win32_private_security_release(
    SeenWin32PrivateSecurity* security) {
    if (!security) return;
    if (security->token) CloseHandle(security->token);
    seen_runtime_free_budgeted(security->token_user,
        (int64_t)security->token_user_bytes);
    seen_runtime_free_budgeted(security->acl, (int64_t)security->acl_bytes);
    memset(security, 0, sizeof(*security));
}

static bool seen_win32_private_security_init(
    SeenWin32PrivateSecurity* security) {
    memset(security, 0, sizeof(*security));
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY,
            &security->token)) {
        return false;
    }
    DWORD token_bytes = 0;
    (void)GetTokenInformation(security->token, TokenUser, NULL, 0,
        &token_bytes);
    if (token_bytes == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        seen_win32_private_security_release(security);
        return false;
    }
    security->token_user = (TOKEN_USER*)seen_try_malloc(token_bytes);
    if (!security->token_user) {
        seen_oom_abort("Seen package request token", token_bytes);
    }
    security->token_user_bytes = token_bytes;
    if (!GetTokenInformation(security->token, TokenUser,
            security->token_user, token_bytes, &token_bytes) ||
        !IsValidSid(security->token_user->User.Sid)) {
        seen_win32_private_security_release(security);
        return false;
    }
    DWORD sid_bytes = GetLengthSid(security->token_user->User.Sid);
    DWORD acl_bytes = (DWORD)sizeof(ACL) +
        (DWORD)sizeof(ACCESS_ALLOWED_ACE) - (DWORD)sizeof(DWORD) + sid_bytes;
    security->acl = (PACL)seen_try_malloc(acl_bytes);
    if (!security->acl) {
        seen_oom_abort("Seen package request ACL", acl_bytes);
    }
    security->acl_bytes = acl_bytes;
    if (!InitializeAcl(security->acl, acl_bytes, ACL_REVISION) ||
        !AddAccessAllowedAceEx(security->acl, ACL_REVISION,
            OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE, GENERIC_ALL,
            security->token_user->User.Sid) ||
        !InitializeSecurityDescriptor(&security->descriptor,
            SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&security->descriptor, TRUE,
            security->acl, FALSE) ||
        !SetSecurityDescriptorControl(&security->descriptor,
            SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
        seen_win32_private_security_release(security);
        return false;
    }
    security->attributes.nLength = sizeof(security->attributes);
    security->attributes.lpSecurityDescriptor = &security->descriptor;
    security->attributes.bInheritHandle = FALSE;
    return true;
}

static bool seen_win32_join_path(wchar_t* output, size_t capacity,
    const wchar_t* directory, const wchar_t* leaf) {
    size_t directory_length = wcslen(directory);
    size_t leaf_length = wcslen(leaf);
    bool needs_separator = directory_length > 0 &&
        directory[directory_length - 1] != L'\\' &&
        directory[directory_length - 1] != L'/';
    size_t total = directory_length + (needs_separator ? 1U : 0U) +
        leaf_length;
    if (total + 1 > capacity) return false;
    memcpy(output, directory, directory_length * sizeof(wchar_t));
    size_t cursor = directory_length;
    if (needs_separator) output[cursor++] = L'\\';
    memcpy(output + cursor, leaf, (leaf_length + 1) * sizeof(wchar_t));
    return true;
}

static bool seen_win32_write_request(HANDLE file, const char* content,
    size_t length) {
    size_t written = 0;
    while (written < length) {
        size_t remaining = length - written;
        DWORD chunk = remaining > (size_t)MAXDWORD ? MAXDWORD :
            (DWORD)remaining;
        DWORD count = 0;
        if (!WriteFile(file, content + written, chunk, &count, NULL) ||
            count == 0) {
            return false;
        }
        written += (size_t)count;
    }
    return FlushFileBuffers(file) != 0;
}

static volatile LONG seen_win32_request_counter = 0;

typedef BOOLEAN (WINAPI *SeenWin32RandomBytes)(PVOID, ULONG);

static bool seen_win32_random_bytes(void* output, ULONG length) {
    HMODULE advapi = GetModuleHandleW(L"advapi32.dll");
    if (!advapi) return false;
    SeenWin32RandomBytes generate = (SeenWin32RandomBytes)(uintptr_t)
        GetProcAddress(advapi, "SystemFunction036");
    return generate && generate(output, length) != FALSE;
}

static bool seen_win32_create_private_request(const char* content,
    size_t length, wchar_t* directory_path, size_t directory_capacity,
    wchar_t* request_path, size_t request_capacity, HANDLE* directory_handle,
    HANDLE* request_handle) {
    *directory_handle = INVALID_HANDLE_VALUE;
    *request_handle = INVALID_HANDLE_VALUE;
    SeenWin32PrivateSecurity security;
    if (!seen_win32_private_security_init(&security)) return false;

    wchar_t temp_root[32768];
    DWORD temp_length = GetTempPathW(
        (DWORD)(sizeof(temp_root) / sizeof(temp_root[0])), temp_root);
    if (temp_length == 0 || temp_length >=
        (DWORD)(sizeof(temp_root) / sizeof(temp_root[0]))) {
        seen_win32_private_security_release(&security);
        return false;
    }

    bool created = false;
    for (int attempt = 0; attempt < 64; attempt++) {
        DWORD nonce[4];
        if (!seen_win32_random_bytes(nonce, (ULONG)sizeof(nonce))) break;
        wchar_t leaf[128];
        LONG counter = InterlockedIncrement(&seen_win32_request_counter);
        int leaf_length = _snwprintf(leaf,
            sizeof(leaf) / sizeof(leaf[0]),
            L"seen-pkg-%08lx%08lx%08lx%08lx-%ld",
            (unsigned long)nonce[0], (unsigned long)nonce[1],
            (unsigned long)nonce[2], (unsigned long)nonce[3],
            (long)counter);
        if (leaf_length <= 0 || (size_t)leaf_length >=
            sizeof(leaf) / sizeof(leaf[0]) ||
            !seen_win32_join_path(directory_path, directory_capacity,
                temp_root, leaf)) {
            break;
        }
        if (CreateDirectoryW(directory_path, &security.attributes)) {
            created = true;
            break;
        }
        DWORD create_error = GetLastError();
        if (create_error != ERROR_ALREADY_EXISTS &&
            create_error != ERROR_FILE_EXISTS) {
            break;
        }
    }
    if (!created) {
        seen_win32_private_security_release(&security);
        return false;
    }

    *directory_handle = CreateFileW(directory_path, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    BY_HANDLE_FILE_INFORMATION directory_info;
    if (*directory_handle == INVALID_HANDLE_VALUE ||
        !GetFileInformationByHandle(*directory_handle, &directory_info) ||
        !(directory_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (directory_info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !seen_win32_join_path(request_path, request_capacity, directory_path,
            L"request")) {
        if (*directory_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(*directory_handle);
            *directory_handle = INVALID_HANDLE_VALUE;
        }
        RemoveDirectoryW(directory_path);
        seen_win32_private_security_release(&security);
        return false;
    }

    *request_handle = CreateFileW(request_path, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ, &security.attributes, CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_OPEN_REPARSE_POINT |
            FILE_FLAG_WRITE_THROUGH,
        NULL);
    BY_HANDLE_FILE_INFORMATION request_info;
    bool request_ok = *request_handle != INVALID_HANDLE_VALUE &&
        GetFileInformationByHandle(*request_handle, &request_info) &&
        !(request_info.dwFileAttributes &
            (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        seen_win32_write_request(*request_handle, content, length);
    seen_win32_private_security_release(&security);
    if (!request_ok) {
        if (*request_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(*request_handle);
            *request_handle = INVALID_HANDLE_VALUE;
        }
        DeleteFileW(request_path);
        CloseHandle(*directory_handle);
        *directory_handle = INVALID_HANDLE_VALUE;
        RemoveDirectoryW(directory_path);
        return false;
    }
    return true;
}
#endif

// Atomic text writes are implemented entirely in the runtime so bootstrap
// callers never have to guess a temporary name, remove a pre-existing path, or
// treat a partial write as success. Temporary files are created exclusively in
// the destination directory and are removed only by the call that created
// them.
#if !defined(SEEN_TEST_ATOMIC_IO_FAILURE_INJECTION)
enum {
    SEEN_ATOMIC_IO_FAIL_NONE = 0,
    SEEN_ATOMIC_IO_FAIL_WRITE = 1,
    SEEN_ATOMIC_IO_FAIL_SYNC = 2,
    SEEN_ATOMIC_IO_FAIL_CLOSE = 3,
    SEEN_ATOMIC_IO_FAIL_RENAME = 4
};
#endif

#if defined(SEEN_TEST_ATOMIC_IO_FAILURE_INJECTION)
#if defined(_MSC_VER)
static __declspec(thread) int64_t seen_atomic_io_failure_stage = 0;
static __declspec(thread) int64_t seen_atomic_io_forced_collisions = 0;
#else
static _Thread_local int64_t seen_atomic_io_failure_stage = 0;
static _Thread_local int64_t seen_atomic_io_forced_collisions = 0;
#endif

void seen_test_atomic_write_fail_stage(int64_t stage) {
    seen_atomic_io_failure_stage = stage;
}

void seen_test_atomic_write_force_collisions(int64_t attempts) {
    seen_atomic_io_forced_collisions = attempts > 0 ? attempts : 0;
}

static bool seen_atomic_io_should_fail(int64_t stage) {
    return seen_atomic_io_failure_stage == stage;
}

static bool seen_atomic_io_force_collision(unsigned char* output,
    size_t length) {
    if (seen_atomic_io_forced_collisions <= 0) return false;
    seen_atomic_io_forced_collisions--;
    memset(output, 0, length);
    return true;
}
#else
static bool seen_atomic_io_should_fail(int64_t stage) {
    (void)stage;
    return false;
}

static bool seen_atomic_io_force_collision(unsigned char* output,
    size_t length) {
    (void)output;
    (void)length;
    return false;
}
#endif

#ifdef _WIN32
static wchar_t* seen_atomic_utf8_to_full_path(SeenString path) {
    if (seen_str_len(path) <= 0 || seen_str_len(path) > INT_MAX || !seen_str_ptr(&path) ||
        memchr(seen_str_ptr(&path), '\0', (size_t)seen_str_len(path)) != NULL) {
        return NULL;
    }
    int wide_length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        seen_str_ptr(&path), (int)seen_str_len(path), NULL, 0);
    if (wide_length <= 0) return NULL;
    wchar_t* wide = (wchar_t*)malloc(
        ((size_t)wide_length + 1U) * sizeof(wchar_t));
    if (!wide) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, seen_str_ptr(&path),
            (int)seen_str_len(path), wide, wide_length) != wide_length) {
        free(wide);
        return NULL;
    }
    wide[wide_length] = L'\0';

    DWORD required = GetFullPathNameW(wide, 0, NULL, NULL);
    if (required == 0 || required >= 32767U) {
        free(wide);
        return NULL;
    }
    wchar_t* full = (wchar_t*)malloc(
        ((size_t)required + 1U) * sizeof(wchar_t));
    if (!full) {
        free(wide);
        return NULL;
    }
    DWORD actual = GetFullPathNameW(wide, required + 1U, full, NULL);
    free(wide);
    if (actual == 0 || actual > required) {
        free(full);
        return NULL;
    }
    return full;
}

static bool seen_win32_atomic_destination_allowed(const wchar_t* path) {
    DWORD attributes = GetFileAttributesW(path);
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        return (attributes & (FILE_ATTRIBUTE_DIRECTORY |
            FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
    }
    DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

static bool seen_win32_atomic_write_all(HANDLE file, const char* content,
    size_t length) {
    size_t written = 0;
    while (written < length) {
        size_t remaining = length - written;
        DWORD chunk = remaining > (size_t)MAXDWORD ? MAXDWORD :
            (DWORD)remaining;
        DWORD count = 0;
        if (!WriteFile(file, content + written, chunk, &count, NULL) ||
            count == 0) {
            return false;
        }
        written += (size_t)count;
    }
    return true;
}

static bool seen_win32_atomic_replace(const wchar_t* temporary,
    const wchar_t* destination) {
    for (int attempt = 0; attempt < 256; attempt++) {
        // A concurrent writer can replace destination between retries. Reject
        // reparse points and non-files every time rather than only before the
        // first commit attempt.
        if (!seen_win32_atomic_destination_allowed(destination)) return false;
        if (MoveFileExW(temporary, destination,
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return true;
        }
        DWORD error = GetLastError();
        if (error != ERROR_ACCESS_DENIED &&
            error != ERROR_SHARING_VIOLATION &&
            error != ERROR_LOCK_VIOLATION) {
            return false;
        }
        // Sharing conflicts are transient when multiple well-behaved writers
        // commit at once. Keep the retry bounded so an externally locked
        // destination still fails predictably.
        Sleep(1);
    }
    return false;
}

static bool seen_write_text_atomic_platform(SeenString path,
    SeenString content) {
    wchar_t* destination = seen_atomic_utf8_to_full_path(path);
    wchar_t* temporary = NULL;
    HANDLE temporary_handle = INVALID_HANDLE_VALUE;
    bool temporary_created = false;
    bool committed = false;
    bool result = false;
    if (!destination || !seen_win32_atomic_destination_allowed(destination)) {
        goto cleanup;
    }

    size_t destination_length = wcslen(destination);
    size_t prefix_length = 0;
    for (size_t i = 0; i < destination_length; i++) {
        if (destination[i] == L'\\' || destination[i] == L'/') {
            prefix_length = i + 1U;
        }
    }
    const wchar_t* destination_leaf = destination + prefix_length;
    if (destination_leaf[0] == L'\0' ||
        (wcscmp(destination_leaf, L".") == 0) ||
        (wcscmp(destination_leaf, L"..") == 0)) {
        goto cleanup;
    }

    static const wchar_t temporary_prefix[] = L".seen-tmp.";
    const size_t nonce_hex_length = 32U;
    size_t temporary_capacity = prefix_length +
        (sizeof(temporary_prefix) / sizeof(temporary_prefix[0]) - 1U) +
        nonce_hex_length + 1U;
    if (temporary_capacity >= 32767U ||
        temporary_capacity > SIZE_MAX / sizeof(wchar_t)) {
        goto cleanup;
    }
    temporary = (wchar_t*)malloc(temporary_capacity * sizeof(wchar_t));
    if (!temporary) goto cleanup;
    memcpy(temporary, destination, prefix_length * sizeof(wchar_t));
    memcpy(temporary + prefix_length, temporary_prefix,
        (sizeof(temporary_prefix) / sizeof(temporary_prefix[0]) - 1U) *
            sizeof(wchar_t));
    size_t nonce_start = prefix_length +
        (sizeof(temporary_prefix) / sizeof(temporary_prefix[0]) - 1U);
    static const wchar_t hex[] = L"0123456789abcdef";

    for (int attempt = 0; attempt < 64; attempt++) {
        unsigned char nonce[16];
        if (!seen_atomic_io_force_collision(nonce, sizeof(nonce)) &&
            !seen_win32_random_bytes(nonce, (ULONG)sizeof(nonce))) {
            goto cleanup;
        }
        for (size_t i = 0; i < sizeof(nonce); i++) {
            temporary[nonce_start + i * 2U] = hex[nonce[i] >> 4U];
            temporary[nonce_start + i * 2U + 1U] = hex[nonce[i] & 0x0fU];
        }
        temporary[nonce_start + nonce_hex_length] = L'\0';
        temporary_handle = CreateFileW(temporary, GENERIC_WRITE, 0, NULL,
            CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY |
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH,
            NULL);
        if (temporary_handle != INVALID_HANDLE_VALUE) {
            temporary_created = true;
            break;
        }
        DWORD error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) {
            goto cleanup;
        }
    }
    if (!temporary_created) goto cleanup;

    BY_HANDLE_FILE_INFORMATION temporary_info;
    if (!GetFileInformationByHandle(temporary_handle, &temporary_info) ||
        (temporary_info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
            FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        goto cleanup;
    }

    if (seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_WRITE)) {
        size_t prefix = (size_t)seen_str_len(content) / 2U;
        if (prefix > 0) {
            (void)seen_win32_atomic_write_all(temporary_handle,
                seen_str_ptr(&content), prefix);
        }
        goto cleanup;
    }
    if (!seen_win32_atomic_write_all(temporary_handle, seen_str_ptr(&content),
            (size_t)seen_str_len(content)) ||
        seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_SYNC) ||
        !FlushFileBuffers(temporary_handle)) {
        goto cleanup;
    }

    bool close_ok = CloseHandle(temporary_handle) != 0;
    temporary_handle = INVALID_HANDLE_VALUE;
    if (seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_CLOSE)) {
        close_ok = false;
    }
    if (!close_ok ||
        !seen_win32_atomic_destination_allowed(destination) ||
        seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_RENAME)) {
        goto cleanup;
    }

    if (!seen_win32_atomic_replace(temporary, destination)) {
        goto cleanup;
    }
    committed = true;
    result = true;

cleanup:
    if (temporary_handle != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(temporary_handle);
    }
    if (temporary_created && !committed && temporary) {
        (void)DeleteFileW(temporary);
    }
    free(temporary);
    free(destination);
    return result;
}
#else
typedef struct {
    char* directory;
    char* leaf;
} SeenAtomicPath;

static void seen_atomic_path_release(SeenAtomicPath* path) {
    if (!path) return;
    free(path->directory);
    free(path->leaf);
    path->directory = NULL;
    path->leaf = NULL;
}

static bool seen_atomic_path_split(SeenString source, SeenAtomicPath* result) {
    memset(result, 0, sizeof(*result));
    if (seen_str_len(source) <= 0 || !seen_str_ptr(&source) ||
        (uint64_t)seen_str_len(source) > (uint64_t)SIZE_MAX - 1U ||
        memchr(seen_str_ptr(&source), '\0', (size_t)seen_str_len(source)) != NULL) {
        return false;
    }
    size_t length = (size_t)seen_str_len(source);
    size_t slash = SIZE_MAX;
    for (size_t i = 0; i < length; i++) {
        if (seen_str_ptr(&source)[i] == '/') slash = i;
    }
    size_t leaf_start = slash == SIZE_MAX ? 0U : slash + 1U;
    size_t leaf_length = length - leaf_start;
    if (leaf_length == 0 ||
        (leaf_length == 1 && seen_str_ptr(&source)[leaf_start] == '.') ||
        (leaf_length == 2 && seen_str_ptr(&source)[leaf_start] == '.' &&
            seen_str_ptr(&source)[leaf_start + 1U] == '.')) {
        return false;
    }

    size_t directory_length = 0;
    const char* directory_source = ".";
    if (slash == 0) {
        directory_source = "/";
        directory_length = 1;
    } else if (slash != SIZE_MAX) {
        directory_source = seen_str_ptr(&source);
        directory_length = slash;
    } else {
        directory_length = 1;
    }
    result->directory = (char*)malloc(directory_length + 1U);
    result->leaf = (char*)malloc(leaf_length + 1U);
    if (!result->directory || !result->leaf) {
        seen_atomic_path_release(result);
        return false;
    }
    memcpy(result->directory, directory_source, directory_length);
    result->directory[directory_length] = '\0';
    memcpy(result->leaf, seen_str_ptr(&source) + leaf_start, leaf_length);
    result->leaf[leaf_length] = '\0';
    return true;
}

static bool seen_posix_atomic_destination_allowed(int directory_fd,
    const char* leaf, bool* exists, mode_t* mode) {
    struct stat info;
    if (fstatat(directory_fd, leaf, &info, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(info.st_mode)) return false;
        *exists = true;
        *mode = info.st_mode;
        return true;
    }
    if (errno != ENOENT) return false;
    *exists = false;
    *mode = 0;
    return true;
}

static bool seen_posix_random_bytes(unsigned char* output, size_t length) {
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int random_fd = open("/dev/urandom", flags);
    if (random_fd < 0) return false;
#ifndef O_CLOEXEC
    int descriptor_flags = fcntl(random_fd, F_GETFD);
    if (descriptor_flags < 0 ||
        fcntl(random_fd, F_SETFD, descriptor_flags | FD_CLOEXEC) != 0) {
        close(random_fd);
        return false;
    }
#endif
    size_t read_count = 0;
    while (read_count < length) {
        ssize_t count = read(random_fd, output + read_count,
            length - read_count);
        if (count < 0) {
            if (errno == EINTR) continue;
            close(random_fd);
            return false;
        }
        if (count == 0) {
            close(random_fd);
            return false;
        }
        read_count += (size_t)count;
    }
    return close(random_fd) == 0;
}

static bool seen_posix_atomic_sync_file(int fd) {
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (fcntl(fd, F_FULLFSYNC) == 0) return true;
    if (errno != EINVAL
#ifdef ENOTSUP
        && errno != ENOTSUP
#endif
    ) {
        return false;
    }
#endif
    return fsync(fd) == 0;
}

static bool seen_posix_atomic_sync_directory(int fd) {
    if (fsync(fd) == 0) return true;
    int error = errno;
    if (error == EINVAL || error == EROFS) return true;
#ifdef ENOTSUP
    if (error == ENOTSUP) return true;
#endif
#ifdef EOPNOTSUPP
    if (error == EOPNOTSUPP) return true;
#endif
    return false;
}

static bool seen_write_text_atomic_platform(SeenString path,
    SeenString content) {
    SeenAtomicPath destination;
    int directory_fd = -1;
    int temporary_fd = -1;
    bool temporary_created = false;
    bool committed = false;
    bool result = false;
    char temporary_leaf[64] = {0};
    bool destination_exists = false;
    mode_t destination_mode = 0;

    if (!seen_atomic_path_split(path, &destination)) return false;
    int directory_flags = O_RDONLY;
#ifdef O_CLOEXEC
    directory_flags |= O_CLOEXEC;
#endif
#ifdef O_DIRECTORY
    directory_flags |= O_DIRECTORY;
#endif
    directory_fd = open(destination.directory, directory_flags);
    if (directory_fd < 0) goto cleanup;
#ifndef O_CLOEXEC
    int descriptor_flags = fcntl(directory_fd, F_GETFD);
    if (descriptor_flags < 0 || fcntl(directory_fd, F_SETFD,
            descriptor_flags | FD_CLOEXEC) != 0) {
        goto cleanup;
    }
#endif
    struct stat directory_info;
    if (fstat(directory_fd, &directory_info) != 0 ||
        !S_ISDIR(directory_info.st_mode) ||
        !seen_posix_atomic_destination_allowed(directory_fd,
            destination.leaf, &destination_exists, &destination_mode)) {
        goto cleanup;
    }

    static const char prefix[] = ".seen-tmp.";
    static const char hex[] = "0123456789abcdef";
    for (int attempt = 0; attempt < 64; attempt++) {
        unsigned char nonce[16];
        if (!seen_atomic_io_force_collision(nonce, sizeof(nonce)) &&
            !seen_posix_random_bytes(nonce, sizeof(nonce))) goto cleanup;
        memcpy(temporary_leaf, prefix, sizeof(prefix) - 1U);
        size_t cursor = sizeof(prefix) - 1U;
        for (size_t i = 0; i < sizeof(nonce); i++) {
            temporary_leaf[cursor++] = hex[nonce[i] >> 4U];
            temporary_leaf[cursor++] = hex[nonce[i] & 0x0fU];
        }
        temporary_leaf[cursor] = '\0';
        int create_flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
        create_flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
        create_flags |= O_NOFOLLOW;
#endif
        temporary_fd = openat(directory_fd, temporary_leaf, create_flags,
            destination_exists ? 0600 : 0666);
        if (temporary_fd >= 0) {
            temporary_created = true;
            break;
        }
        if (errno != EEXIST) goto cleanup;
    }
    if (!temporary_created) goto cleanup;

#ifndef O_CLOEXEC
    int temporary_descriptor_flags = fcntl(temporary_fd, F_GETFD);
    if (temporary_descriptor_flags < 0 || fcntl(temporary_fd, F_SETFD,
            temporary_descriptor_flags | FD_CLOEXEC) != 0) {
        goto cleanup;
    }
#endif
    struct stat temporary_info;
    if (fstat(temporary_fd, &temporary_info) != 0 ||
        !S_ISREG(temporary_info.st_mode) || temporary_info.st_nlink != 1) {
        goto cleanup;
    }
    if (destination_exists &&
        fchmod(temporary_fd, destination_mode & 0777) != 0) {
        goto cleanup;
    }

    if (seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_WRITE)) {
        size_t partial = (size_t)seen_str_len(content) / 2U;
        if (partial > 0) {
            (void)seen_write_all_fd(temporary_fd, seen_str_ptr(&content), partial);
        }
        goto cleanup;
    }
    if (!seen_write_all_fd(temporary_fd, seen_str_ptr(&content),
            (size_t)seen_str_len(content)) ||
        seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_SYNC) ||
        !seen_posix_atomic_sync_file(temporary_fd)) {
        goto cleanup;
    }

    int close_status = close(temporary_fd);
    temporary_fd = -1;
    if (seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_CLOSE)) {
        close_status = -1;
    }
    if (close_status != 0 ||
        !seen_posix_atomic_sync_directory(directory_fd)) {
        goto cleanup;
    }

    bool current_destination_exists = false;
    mode_t current_destination_mode = 0;
    if (!seen_posix_atomic_destination_allowed(directory_fd,
            destination.leaf, &current_destination_exists,
            &current_destination_mode) ||
        seen_atomic_io_should_fail(SEEN_ATOMIC_IO_FAIL_RENAME)) {
        goto cleanup;
    }
    if (renameat(directory_fd, temporary_leaf, directory_fd,
            destination.leaf) != 0) {
        goto cleanup;
    }
    committed = true;
    // The data file was synchronized before commit. Synchronize the directory
    // entry when supported; after rename succeeds the transaction is committed,
    // so a late directory-sync error must not be reported as an unchanged-file
    // failure.
    (void)seen_posix_atomic_sync_directory(directory_fd);
    result = true;

cleanup:
    if (temporary_fd >= 0) (void)close(temporary_fd);
    if (temporary_created && !committed && directory_fd >= 0) {
        (void)unlinkat(directory_fd, temporary_leaf, 0);
    }
    if (directory_fd >= 0) (void)close(directory_fd);
    seen_atomic_path_release(&destination);
    return result;
}
#endif

bool seen_write_text_atomic(SeenString path, SeenString content) {
    if (seen_str_len(content) < 0 ||
        ((uint64_t)seen_str_len(content) > (uint64_t)SIZE_MAX) ||
        (seen_str_len(content) > 0 && !seen_str_ptr(&content))) {
        return false;
    }
    return seen_write_text_atomic_platform(path, content);
}

static char* seen_package_helper_path(const char* explicit_path,
    size_t explicit_length) {
    if (explicit_length > 0) {
        if (memchr(explicit_path, '\0', explicit_length) != NULL) return NULL;
        char* result = (char*)seen_try_malloc((int64_t)explicit_length + 1);
        if (!result) seen_oom_abort("seen package helper path",
            (int64_t)explicit_length + 1);
        memcpy(result, explicit_path, explicit_length);
        result[explicit_length] = '\0';
        return result;
    }

    const char* override_path = getenv("SEEN_PACKAGE_CLIENT");
    if (override_path && override_path[0] != '\0') {
        size_t override_length = strlen(override_path);
        char* result = (char*)seen_try_malloc((int64_t)override_length + 1);
        if (!result) seen_oom_abort("seen package helper override",
            (int64_t)override_length + 1);
        memcpy(result, override_path, override_length + 1);
        return result;
    }

    SeenString executable = __CurrentExecutablePath();
    if (seen_str_len(executable) <= 0 || seen_str_ptr(&executable) == NULL) return NULL;
    size_t length = (size_t)seen_str_len(executable);
    size_t directory_length = length;
    while (directory_length > 0 &&
        seen_str_ptr(&executable)[directory_length - 1] != '/' &&
        seen_str_ptr(&executable)[directory_length - 1] != '\\') {
        directory_length--;
    }
#ifdef _WIN32
    const char* helper_name = "seen-pkg.exe";
#else
    const char* helper_name = "seen-pkg";
#endif
    size_t helper_length = strlen(helper_name);
    char* result = (char*)seen_try_malloc(
        (int64_t)(directory_length + helper_length + 1));
    if (!result) seen_oom_abort("seen package helper sibling",
        (int64_t)(directory_length + helper_length + 1));
    memcpy(result, seen_str_ptr(&executable), directory_length);
    memcpy(result + directory_length, helper_name, helper_length + 1);
    seen_string_release_owned(executable);
    return result;
}

/* Every seen_package_helper_path result is NUL-free before its terminator. */
static void seen_package_helper_path_free(char* helper_path) {
    if (!helper_path) return;
    seen_runtime_free_budgeted(helper_path, (int64_t)strlen(helper_path) + 1);
}

static int64_t seen_execute_exact_request_frame(SeenString frame,
    bool* handled) {
    static const char prefix[] = "SEEN_EXACT_REQUEST_V1\n";
    const size_t prefix_length = sizeof(prefix) - 1;
    *handled = false;
    if (seen_str_len(frame) < (int64_t)prefix_length || seen_str_ptr(&frame) == NULL ||
        memcmp(seen_str_ptr(&frame), prefix, prefix_length) != 0) {
        return 0;
    }
    *handled = true;

    size_t length = (size_t)seen_str_len(frame);
    size_t cursor = prefix_length;
    size_t path_length = 0;
    size_t digits = 0;
    while (cursor < length && seen_str_ptr(&frame)[cursor] != '\n') {
        unsigned char ch = (unsigned char)seen_str_ptr(&frame)[cursor];
        if (ch < '0' || ch > '9' || digits >= 10) return 126;
        if (path_length > (32768U - (size_t)(ch - '0')) / 10U) return 126;
        path_length = path_length * 10U + (size_t)(ch - '0');
        cursor++;
        digits++;
    }
    if (digits == 0 || cursor >= length || seen_str_ptr(&frame)[cursor] != '\n') {
        return 126;
    }
    cursor++;
    if (path_length > length - cursor) return 126;
    const char* explicit_path = seen_str_ptr(&frame) + cursor;
    cursor += path_length;
    const char* request_content = seen_str_ptr(&frame) + cursor;
    size_t request_length = length - cursor;
    if (request_length == 0 || request_length > 8U * 1024U * 1024U) {
        return 126;
    }

    char* helper_path = seen_package_helper_path(explicit_path, path_length);
    if (!helper_path) return 127;

#ifdef _WIN32
    wchar_t request_directory[32768];
    wchar_t request_path[32768];
    HANDLE request_directory_handle = INVALID_HANDLE_VALUE;
    HANDLE request_handle = INVALID_HANDLE_VALUE;
    if (!seen_win32_create_private_request(request_content, request_length,
            request_directory,
            sizeof(request_directory) / sizeof(request_directory[0]),
            request_path, sizeof(request_path) / sizeof(request_path[0]),
            &request_directory_handle, &request_handle)) {
        seen_package_helper_path_free(helper_path);
        return 126;
    }
    wchar_t* wide_helper_path = seen_win32_utf8_to_wide(helper_path,
        strlen(helper_path), "Seen package helper path");
    if (!wide_helper_path) {
        CloseHandle(request_handle);
        DeleteFileW(request_path);
        CloseHandle(request_directory_handle);
        RemoveDirectoryW(request_directory);
        seen_package_helper_path_free(helper_path);
        return 127;
    }
#else
    const char* temp_directory = getenv("TMPDIR");
    if (!seen_posix_temp_directory_is_safe(temp_directory)) {
        temp_directory = "/tmp";
    }
    if (!seen_posix_temp_directory_is_safe(temp_directory)) {
        seen_package_helper_path_free(helper_path);
        return 126;
    }
    size_t temp_length = strlen(temp_directory);
    static const char suffix[] = "/seen-pkg-request.XXXXXX";
    if (temp_length > 4096 - sizeof(suffix)) {
        seen_package_helper_path_free(helper_path);
        return 126;
    }
    const int64_t request_path_bytes = (int64_t)(temp_length + sizeof(suffix));
    char* request_path = (char*)seen_try_malloc(request_path_bytes);
    if (!request_path) seen_oom_abort("seen package request path",
        (int64_t)(temp_length + sizeof(suffix)));
    memcpy(request_path, temp_directory, temp_length);
    memcpy(request_path + temp_length, suffix, sizeof(suffix));
    int request_fd = mkstemp(request_path);
    if (request_fd < 0) {
        seen_runtime_free_budgeted(request_path, request_path_bytes);
        seen_package_helper_path_free(helper_path);
        return 126;
    }
    // Remove the directory entry before writing any request bytes. The helper
    // opens the inherited descriptor through the process fd namespace, so a
    // swapped TMPDIR parent or pathname can never replace the verified file.
    bool write_ok = fchmod(request_fd, 0600) == 0;
    bool request_unlinked = unlink(request_path) == 0;
    write_ok = write_ok && request_unlinked;
    if (write_ok) {
        write_ok = seen_write_all_fd(request_fd, request_content,
            request_length);
    }
    if (write_ok && fsync(request_fd) != 0) write_ok = false;
    if (write_ok && lseek(request_fd, 0, SEEK_SET) < 0) write_ok = false;
    int descriptor_flags = fcntl(request_fd, F_GETFD);
    if (write_ok && (descriptor_flags < 0 ||
            fcntl(request_fd, F_SETFD, descriptor_flags & ~FD_CLOEXEC) != 0)) {
        write_ok = false;
    }
    if (!write_ok) {
        if (!request_unlinked) unlink(request_path);
        seen_runtime_free_budgeted(request_path, request_path_bytes);
        close(request_fd);
        seen_package_helper_path_free(helper_path);
        return 126;
    }
    seen_runtime_free_budgeted(request_path, request_path_bytes);
    char request_fd_path[64];
#ifdef __APPLE__
    int request_fd_path_length = snprintf(request_fd_path,
        sizeof(request_fd_path), "/dev/fd/%d", request_fd);
#else
    int request_fd_path_length = snprintf(request_fd_path,
        sizeof(request_fd_path), "/proc/self/fd/%d", request_fd);
#endif
    if (request_fd_path_length <= 0 ||
        (size_t)request_fd_path_length >= sizeof(request_fd_path)) {
        close(request_fd);
        seen_package_helper_path_free(helper_path);
        return 126;
    }
#endif

#ifdef _WIN32
    int64_t status = seen_execute_program_request_wide(wide_helper_path,
        request_path);
    seen_win32_wide_free(wide_helper_path);
#else
    SeenString helper = {(int64_t)strlen(helper_path), helper_path};
    SeenString request = {(int64_t)request_fd_path_length, request_fd_path};
    int64_t status = __ExecuteProgramRequest(helper, request);
#endif
#ifdef _WIN32
    CloseHandle(request_handle);
    DeleteFileW(request_path);
    CloseHandle(request_directory_handle);
    RemoveDirectoryW(request_directory);
#else
    close(request_fd);
#endif
    seen_package_helper_path_free(helper_path);
    return status;
}

static int seen_hex_nibble(unsigned char value) {
    if (value >= '0' && value <= '9') return (int)(value - '0');
    if (value >= 'a' && value <= 'f') return (int)(value - 'a') + 10;
    if (value >= 'A' && value <= 'F') return (int)(value - 'A') + 10;
    return -1;
}

#ifdef _WIN32
static SeenString seen_win32_final_path(const char* raw_path,
    size_t raw_length) {
    SeenString empty = {0, ""};
    wchar_t* wide_path = seen_win32_utf8_to_wide(raw_path, raw_length,
        "Seen canonical path input");
    if (!wide_path) return empty;
    HANDLE handle = CreateFileW(wide_path, 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    seen_win32_wide_free(wide_path);
    if (handle == INVALID_HANDLE_VALUE) return empty;

    DWORD needed = GetFinalPathNameByHandleW(handle, NULL, 0,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed == 0 || needed > 32767) {
        CloseHandle(handle);
        return empty;
    }
    const int64_t final_path_bytes =
        ((int64_t)needed + 1) * (int64_t)sizeof(wchar_t);
    wchar_t* final_path = (wchar_t*)seen_try_malloc(final_path_bytes);
    if (!final_path) {
        CloseHandle(handle);
        seen_oom_abort("Seen canonical Windows path",
            ((int64_t)needed + 1) * (int64_t)sizeof(wchar_t));
    }
    DWORD final_length = GetFinalPathNameByHandleW(handle, final_path,
        needed + 1, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(handle);
    if (final_length == 0 || final_length > needed) {
        seen_runtime_free_budgeted(final_path, final_path_bytes);
        return empty;
    }

    const wchar_t* normalized = final_path;
    size_t normalized_length = (size_t)final_length;
    wchar_t* unc_path = NULL;
    int64_t unc_path_bytes = 0;
    if (normalized_length >= 8 &&
        wmemcmp(normalized, L"\\\\?\\UNC\\", 8) == 0) {
        normalized_length = 2 + normalized_length - 8;
        unc_path_bytes =
            ((int64_t)normalized_length + 1) * (int64_t)sizeof(wchar_t);
        unc_path = (wchar_t*)seen_try_malloc(unc_path_bytes);
        if (!unc_path) {
            seen_runtime_free_budgeted(final_path, final_path_bytes);
            seen_oom_abort("Seen canonical UNC path",
                ((int64_t)normalized_length + 1) *
                    (int64_t)sizeof(wchar_t));
        }
        unc_path[0] = L'\\';
        unc_path[1] = L'\\';
        memcpy(unc_path + 2, normalized + 8,
            (normalized_length - 2) * sizeof(wchar_t));
        unc_path[normalized_length] = L'\0';
        normalized = unc_path;
    } else if (normalized_length >= 4 &&
        wmemcmp(normalized, L"\\\\?\\", 4) == 0) {
        normalized += 4;
        normalized_length -= 4;
    }

    int utf8_length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        normalized, (int)normalized_length, NULL, 0, NULL, NULL);
    if (utf8_length <= 0) {
        seen_runtime_free_budgeted(unc_path, unc_path_bytes);
        seen_runtime_free_budgeted(final_path, final_path_bytes);
        return empty;
    }
    char* utf8 = (char*)seen_try_malloc((int64_t)utf8_length + 1);
    if (!utf8) {
        seen_runtime_free_budgeted(unc_path, unc_path_bytes);
        seen_runtime_free_budgeted(final_path, final_path_bytes);
        seen_oom_abort("Seen canonical UTF-8 path", utf8_length + 1);
    }
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, normalized,
            (int)normalized_length, utf8, utf8_length, NULL, NULL) !=
        utf8_length) {
        seen_runtime_free_budgeted(utf8, (int64_t)utf8_length + 1);
        seen_runtime_free_budgeted(unc_path, unc_path_bytes);
        seen_runtime_free_budgeted(final_path, final_path_bytes);
        return empty;
    }
    utf8[utf8_length] = '\0';
    seen_runtime_free_budgeted(unc_path, unc_path_bytes);
    seen_runtime_free_budgeted(final_path, final_path_bytes);
    SeenString result = seen_runtime_copy_string_slice(utf8,
        (int64_t)utf8_length, "Seen canonical UTF-8 path");
    seen_runtime_free_budgeted(utf8, (int64_t)utf8_length + 1);
    return result;
}
#endif

static bool seen_execute_native_command_frame(SeenString command,
    SeenCommandResult* result) {
    static const char current_directory_frame[] =
        "SEEN_CURRENT_DIRECTORY_V1";
    if (seen_str_len(command) == (int64_t)(sizeof(current_directory_frame) - 1) &&
        memcmp(seen_str_ptr(&command), current_directory_frame,
            sizeof(current_directory_frame) - 1) == 0) {
        result->output = __CurrentWorkingDirectory();
        result->success = seen_str_len(result->output) > 0;
        return true;
    }

    static const char canonical_path_prefix[] =
        "SEEN_CANONICAL_PATH_V1_";
    const size_t prefix_length = sizeof(canonical_path_prefix) - 1;
    if (seen_str_len(command) <= (int64_t)prefix_length ||
        memcmp(seen_str_ptr(&command), canonical_path_prefix, prefix_length) != 0) {
        return false;
    }

    const size_t hex_length = (size_t)seen_str_len(command) - prefix_length;
    if ((hex_length & 1u) != 0 || hex_length / 2 > 1024 * 1024) {
        return true;
    }
    const size_t path_length = hex_length / 2;
    char* raw_path = (char*)seen_try_malloc((int64_t)path_length + 1);
    if (!raw_path) {
        seen_oom_abort("Seen canonical path frame", (int64_t)path_length + 1);
    }
    for (size_t index = 0; index < path_length; index++) {
        int high = seen_hex_nibble((unsigned char)seen_str_ptr(&command)[
            prefix_length + index * 2]);
        int low = seen_hex_nibble((unsigned char)seen_str_ptr(&command)[
            prefix_length + index * 2 + 1]);
        if (high < 0 || low < 0 || (high == 0 && low == 0)) {
            seen_runtime_free_budgeted(raw_path, (int64_t)path_length + 1);
            return true;
        }
        raw_path[index] = (char)((high << 4) | low);
    }
    raw_path[path_length] = '\0';

#ifdef _WIN32
    result->output = seen_win32_final_path(raw_path, path_length);
#else
    char* canonical_path = realpath(raw_path, NULL);
    if (canonical_path) {
        result->output = seen_str_owned_cstr(canonical_path, "canonical path");
        free(canonical_path);
    }
#endif
    seen_runtime_free_budgeted(raw_path, (int64_t)path_length + 1);
    result->success = seen_str_len(result->output) > 0;
    return true;
}

// Execute command and capture output. Fixed native frames above reuse this
// stable ABI for bootstrap compatibility and never pass path bytes to a shell.
// Returns a pointer to a malloc'd SeenCommandResult (to avoid ABI issues with large struct returns)
SeenCommandResult* __ExecuteCommand(SeenString cmd) {
    SeenCommandResult* result =
        (SeenCommandResult*)seen_try_malloc((int64_t)sizeof(SeenCommandResult));
    if (!result) seen_oom_abort("__ExecuteCommand result", sizeof(SeenCommandResult));
    result->success = false;
    result->output = seen_str_make("", 0);

    if (seen_execute_native_command_frame(cmd, result)) {
        return result;
    }

    char* ccmd = seen_runtime_cstring(cmd, "__ExecuteCommand command");

#ifdef _WIN32
    FILE* pipe = popen(ccmd, "r");
    seen_runtime_cstring_free(ccmd, cmd);
    if (!pipe) return result;
#else
    // popen() is normally implemented with fork(). Forking a compiler whose
    // address space contains the complete module graph creates a large
    // copy-on-write accounting spike and can be killed inside an otherwise
    // adequately sized hard memory scope. Spawn the shell directly and retain
    // popen's stdout-capture behavior without cloning the compiler process.
    extern char **environ;
    int output_pipe[2];
    if (pipe(output_pipe) != 0) {
        seen_runtime_cstring_free(ccmd, cmd);
        return result;
    }
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        close(output_pipe[0]);
        close(output_pipe[1]);
        seen_runtime_cstring_free(ccmd, cmd);
        return result;
    }
    int actions_ok =
        posix_spawn_file_actions_addclose(&actions, output_pipe[0]) == 0 &&
        posix_spawn_file_actions_adddup2(&actions, output_pipe[1],
            STDOUT_FILENO) == 0 &&
        posix_spawn_file_actions_addclose(&actions, output_pipe[1]) == 0;
    pid_t command_pid = -1;
    char* command_argv[] = {"/bin/sh", "-c", ccmd, NULL};
    int spawn_status = actions_ok
        ? posix_spawn(&command_pid, "/bin/sh", &actions, NULL,
            command_argv, environ)
        : EINVAL;
    posix_spawn_file_actions_destroy(&actions);
    close(output_pipe[1]);
    seen_runtime_cstring_free(ccmd, cmd);
    if (spawn_status != 0) {
        close(output_pipe[0]);
        return result;
    }
    FILE* pipe = fdopen(output_pipe[0], "r");
    if (!pipe) {
        close(output_pipe[0]);
        int ignored_status = 0;
        while (waitpid(command_pid, &ignored_status, 0) < 0 &&
            errno == EINTR) {}
        return result;
    }
#endif

    size_t capacity = 4096;
    char* output = (char*)seen_try_malloc((int64_t)capacity);
    if (!output) seen_oom_abort("__ExecuteCommand output", (int64_t)capacity);
    size_t length = 0;

    char buffer[256];
    while (fgets(buffer, sizeof(buffer), pipe)) {
        size_t buflen = strlen(buffer);
        while (length + buflen >= capacity) {
            size_t old_capacity = capacity;
            if (capacity > (size_t)INT64_MAX / 2) {
                seen_oom_abort("__ExecuteCommand output overflow", INT64_MAX);
            }
            capacity *= 2;
            char* grown = (char*)seen_try_realloc(output,
                (int64_t)old_capacity, (int64_t)capacity);
            if (!grown) {
                seen_oom_abort("__ExecuteCommand output", (int64_t)capacity);
            }
            output = grown;
        }
        memcpy(output + length, buffer, buflen);
        length += buflen;
    }
    output[length] = 0;

    int status;
#ifdef _WIN32
    status = pclose(pipe);
    // On Windows, pclose/_pclose returns the exit code directly
    result->success = (status == 0);
#else
    fclose(pipe);
    pid_t waited;
    do {
        waited = waitpid(command_pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) status = -1;
    result->success = (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
    result->output = seen_runtime_copy_string_slice(output, (int64_t)length,
        "__ExecuteCommand output");
    seen_runtime_free_budgeted(output, (int64_t)capacity);

    return result;
}

// ============================================================================
// Process Primitives (fork/waitpid/exit/getpid)
// ============================================================================

// Fork the current process. Returns child PID in parent, 0 in child, -1 on error.
// Flushes all stdio buffers before forking to avoid duplicate output.
// Uses __ prefix (like all other runtime functions) to avoid linker conflicts with
// Seen-generated wrapper symbols.
// On iOS, fork() returns -1 with errno=ENOSYS at runtime — callers handle this.
// On Windows, fork() is not available — always returns -1.
int64_t seen_process_fork_available(void) {
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    return 0;
#else
    return 1;
#endif
}

int64_t __seen_fork(void) {
#ifdef _WIN32
    return -1;
#else
    fflush(NULL);
    return (int64_t)fork();
#endif
}

// Wait for a child process to exit. Returns the child's exit code, or -1 on error.
// flags=0 for blocking wait; flags=1 for WNOHANG (non-blocking).
int64_t __seen_waitpid(int64_t pid, int64_t flags) {
#ifdef _WIN32
    // fork() always returns -1 on Windows, so waitpid is a no-op
    (void)pid; (void)flags;
    return -1;
#else
    int status = 0;
    pid_t result = waitpid((pid_t)pid, &status, (int)flags);
    if (result < 0) return -1;
    if (WIFEXITED(status)) return (int64_t)WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return (int64_t)(128 + WTERMSIG(status));
    return -1;
#endif
}

// Terminate the current process immediately (bypasses C atexit handlers).
// Safe to call in child processes spawned by __seen_fork().
void __seen_exit(int64_t code) {
    _exit((int)code);
}

// Return the PID of the current process.
int64_t __seen_getpid(void) {
#ifdef _WIN32
    return (int64_t)GetCurrentProcessId();
#else
    return (int64_t)getpid();
#endif
}

// ============================================================================
// Environment Primitive Functions (used by Seen stdlib env.env)
// ============================================================================

// Get command line arguments - returns heap-allocated array (matches LLVM ABI expectation)
SeenArray* __GetCommandLineArgs(void) {
    SeenArray* arr = seen_arr_new_str_ptr();
    int count = g_argc;
    if (g_seen_deterministic_inputs.enabled) {
        if (!g_seen_deterministic_inputs.valid) return arr;
        count = g_seen_deterministic_inputs.argc;
    }
    for (int i = 0; i < count; i++) {
        const char *value = g_seen_deterministic_inputs.enabled
            ? g_seen_deterministic_inputs.args[i] : g_argv[i];
        if (seen_string_rc_active()) {
            // A headered copy; the array takes over its only count.
            SeenString owned = seen_runtime_copy_string_slice(value,
                (int64_t)strlen(value), "command line argument");
            seen_arr_push_str(arr, owned);
            seen_str_release(owned);
            continue;
        }
        SeenString arg = seen_str_copy(value);
        seen_arr_push_str(arr, arg);
    }
    return arr;
}

// Drain only the String owners of an args() snapshot. The caller still owns
// the now-empty Array header and buffer and releases them normally.
void seen_args_release_strings(SeenArray* arguments) {
    if (!arguments) return;
    if (arguments->element_size != (int64_t)sizeof(SeenString) ||
        arguments->len < 0 || arguments->len > arguments->cap ||
        (arguments->len > 0 && !arguments->data)) {
        fprintf(stderr, "seen_args_release_strings: invalid argument snapshot\n");
        abort();
    }
    SeenString* values = (SeenString*)arguments->data;
    int64_t count = arguments->len;
    arguments->len = 0;
    for (int64_t i = 0; i < count; i++) {
        SeenString value = values[i];
        values[i] = (SeenString){0, NULL};
        seen_string_release_owned(value);
    }
}

// Check if environment variable exists
bool __HasEnv(SeenString name) {
    char* cname = seen_runtime_cstring(name, "__HasEnv name");
    const char* val = g_seen_deterministic_inputs.enabled
        ? seen_deterministic_snapshot_env(cname) : getenv(cname);
    seen_runtime_cstring_free(cname, name);
    return val != NULL;
}

// Get environment variable value
SeenString __GetEnv(SeenString name) {
    char* cname = seen_runtime_cstring(name, "__GetEnv name");
    const char* val = g_seen_deterministic_inputs.enabled
        ? seen_deterministic_snapshot_env(cname) : getenv(cname);
    seen_runtime_cstring_free(cname, name);

    if (val) {
        return seen_str_owned_cstr(val, "__GetEnv");
    }
    SeenString empty = { 0, "" };
    return empty;
}

// Set environment variable
bool __SetEnv(SeenString name, SeenString value) {
    if (g_seen_deterministic_inputs.enabled) return false;
    char* cname = seen_runtime_cstring(name, "__SetEnv name");
    char* cvalue = seen_runtime_cstring(value, "__SetEnv value");

#ifdef _WIN32
    int result = _putenv_s(cname, cvalue);
#else
    int result = setenv(cname, cvalue, 1);
#endif
    seen_runtime_cstring_free(cname, name);
    seen_runtime_cstring_free(cvalue, value);
    return result == 0;
}

// Remove environment variable
bool __RemoveEnv(SeenString name) {
    if (g_seen_deterministic_inputs.enabled) return false;
    char* cname = seen_runtime_cstring(name, "__RemoveEnv name");

#ifdef _WIN32
    // On Windows, _putenv with "NAME=" removes the variable
    char* buf = seen_runtime_alloc_chars(seen_str_len(name) + 1, "__RemoveEnv buffer");
    memcpy(buf, cname, seen_str_len(name));
    buf[seen_str_len(name)] = '=';
    buf[seen_str_len(name) + 1] = 0;
    int result = _putenv(buf);
    seen_runtime_free_budgeted(buf, seen_str_len(name) + 2);
#else
    int result = unsetenv(cname);
#endif
    seen_runtime_cstring_free(cname, name);
    return result == 0;
}

// ============================================================================
// String Utility Functions
// ============================================================================

static inline int64_t seen_utf8_char_len(unsigned char c) {
    if ((c & 0x80) == 0) {
        return 1;
    }
    if ((c & 0xE0) == 0xC0) {
        return 2;
    }
    if ((c & 0xF0) == 0xE0) {
        return 3;
    }
    if ((c & 0xF8) == 0xF0) {
        return 4;
    }
    return 1;
}

static int64_t seen_utf8_offset_for_index(SeenString s, int64_t index) {
    if (index <= 0) {
        return 0;
    }

    const unsigned char* data = (const unsigned char*)seen_str_ptr(&s);
    int64_t byte_idx = 0;
    int64_t codepoint_idx = 0;

    while (byte_idx < seen_str_len(s) && codepoint_idx < index) {
        byte_idx += seen_utf8_char_len(data[byte_idx]);
        if (byte_idx > seen_str_len(s)) {
            byte_idx = seen_str_len(s);
        }
        codepoint_idx++;
    }

    return byte_idx;
}

static int64_t seen_utf8_codepoint_count(SeenString s) {
    const unsigned char* data = (const unsigned char*)seen_str_ptr(&s);
    int64_t codepoint_count = 0;
    int64_t byte_idx = 0;

    while (byte_idx < seen_str_len(s)) {
        byte_idx += seen_utf8_char_len(data[byte_idx]);
        if (byte_idx > seen_str_len(s)) {
            byte_idx = seen_str_len(s);
        }
        codepoint_count++;
    }

    return codepoint_count;
}

SeenArray split(SeenString text, SeenString delimiter) {
    SeenArray result = seen_arr_new_str();

    if (seen_str_len(delimiter) == 0) {
        // Split into characters
        int64_t byte_idx = 0;
        while (byte_idx < seen_str_len(text)) {
            int64_t next_byte_idx = byte_idx + seen_utf8_char_len((unsigned char)seen_str_ptr(&text)[byte_idx]);
            if (next_byte_idx > seen_str_len(text)) {
                next_byte_idx = seen_str_len(text);
            }
            int64_t ch_len = next_byte_idx - byte_idx;
            SeenString s = seen_runtime_copy_string_slice(
                seen_str_ptr(&text) + byte_idx, ch_len, "split character");
            seen_arr_push_str(&result, s);
            if (seen_string_rc_active()) seen_str_release(s);
            byte_idx = next_byte_idx;
        }
        return result;
    }

    int64_t start = 0;
    for (int64_t i = 0; i <= seen_str_len(text) - seen_str_len(delimiter); i++) {
        if (memcmp(seen_str_ptr(&text) + i, seen_str_ptr(&delimiter), seen_str_len(delimiter)) == 0) {
            // Found delimiter
            int64_t len = i - start;
            SeenString s = seen_runtime_copy_string_slice(seen_str_ptr(&text) + start,
                len, "split segment");
            seen_arr_push_str(&result, s);
            if (seen_string_rc_active()) seen_str_release(s);
            start = i + seen_str_len(delimiter);
            i = start - 1; // Will be incremented by loop
        }
    }

    // Add remaining part
    int64_t len = seen_str_len(text) - start;
    SeenString s = seen_runtime_copy_string_slice(seen_str_ptr(&text) + start, len,
        "split segment");
    seen_arr_push_str(&result, s);
    if (seen_string_rc_active()) seen_str_release(s);

    return result;
}

/* Bytes of the white space character at `at`, 0 if it is none: the set of
 * str.string's isWhitespace, with the no-break space as its two bytes. */
static inline int64_t seen_whitespace_bytes(const char* data, int64_t at,
    int64_t end) {
    const unsigned char byte = (unsigned char)data[at];
    if (byte == ' ' || (byte >= '\t' && byte <= '\r')) return 1;
    return byte == 0xC2 && at + 1 < end &&
        (unsigned char)data[at + 1] == 0xA0 ? 2 : 0;
}

SeenString seen_text_trim(SeenString text) {
    const char* data = seen_str_ptr(&text);
    int64_t start = 0;
    int64_t end = seen_str_len(text);
    int64_t space;

    while (start < end &&
        (space = seen_whitespace_bytes(data, start, end)) > 0) start += space;
    while (end > start) {
        if (seen_whitespace_bytes(data, end - 1, end) == 1) end--;
        else if (end - 2 >= start &&
            seen_whitespace_bytes(data, end - 2, end) == 2) end -= 2;
        else break;
    }

    if (start == 0 && end == seen_str_len(text)) {
        return seen_string_return_input(text);
    }

    int64_t len = end - start;
    return seen_runtime_copy_string_slice(seen_str_ptr(&text) + start, len, "trim");
}

/* String methods call the seen_text_ functions. The same functions without
 * the prefix serve str.string's free functions and older compilers. */
SEEN_WEAK SeenString trim(SeenString text) { return seen_text_trim(text); }

// ============================================================================
// Array Functions (implementations for LLVM backend linking)
// ============================================================================

// ============================================================================
// Bounds-check failures (FEL-3115)
// ============================================================================

// Set by programs compiled with index checks: accessors that otherwise return
// a default value for an out-of-range index stop the program instead.
static int g_seen_bounds_strict = 0;

void seen_bounds_strict_enable(void) {
    g_seen_bounds_strict = 1;
}

void seen_bounds_fail(int64_t idx, int64_t len, const char* file, int64_t line) {
    fflush(stdout);
    if (file && file[0] != '\0' && line > 0) {
        fprintf(stderr, "PANIC: index out of bounds: index=%lld, length=%lld at %s:%lld\n",
                (long long)idx, (long long)len, file, (long long)line);
    } else if (file && file[0] != '\0') {
        fprintf(stderr, "PANIC: index out of bounds: index=%lld, length=%lld in %s\n",
                (long long)idx, (long long)len, file);
    } else {
        fprintf(stderr, "PANIC: index out of bounds: index=%lld, length=%lld\n",
                (long long)idx, (long long)len);
    }
    abort();
}

static void seen_bounds_strict_fail(const char* what, int64_t idx, int64_t len) {
    fflush(stdout);
    fprintf(stderr, "PANIC: index out of bounds: index=%lld, length=%lld (%s)\n",
            (long long)idx, (long long)len, what);
    abort();
}

#define SEEN_BOUNDS_STRICT_CHECK(what, idx, len) \
    do { \
        if (g_seen_bounds_strict && ((idx) < 0 || (idx) >= (len))) \
            seen_bounds_strict_fail((what), (int64_t)(idx), (int64_t)(len)); \
    } while (0)

// Range [start, end) taken by substring and slice operations.
static void seen_bounds_range_check(const char* what, int64_t start, int64_t end, int64_t len) {
    if (!g_seen_bounds_strict) return;
    if (start < 0 || end > len || start > end) {
        fflush(stdout);
        fprintf(stderr, "PANIC: range out of bounds: start=%lld, end=%lld, length=%lld (%s)\n",
                (long long)start, (long long)end, (long long)len, what);
        abort();
    }
}

// Insertion accepts idx == len (append).
#define SEEN_BOUNDS_STRICT_CHECK_INSERT(what, idx, len) \
    do { \
        if (g_seen_bounds_strict && ((idx) < 0 || (idx) > (len))) \
            seen_bounds_strict_fail((what), (int64_t)(idx), (int64_t)(len)); \
    } while (0)

// Guard emitted before helper-backed array methods. A null array keeps the
// helper's own behaviour.
void seen_arr_bounds_guard(SeenArray* arr, int64_t idx, const char* file, int64_t line) {
    if (!arr) return;
    if (idx < 0 || idx >= arr->len) seen_bounds_fail(idx, arr->len, file, line);
}

static long g_arr_get_str_count = 0;
SeenString seen_arr_get_str(SeenArray a, int64_t idx) {
    g_arr_get_str_count++;
    // Note: codegen may set element_size=8 for String arrays; this is harmless
    // since this function uses sizeof(SeenString) for indexing regardless
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a.len);
    if (idx < 0 || idx >= a.len) {
        SeenString empty = { 0, "" };
        return empty;
    }
    SeenString result = ((SeenString*)a.data)[idx];
    // Validate the result string
    if (seen_str_len(result) < 0 || seen_str_len(result) > 100000000) {
        fprintf(stderr, "seen_arr_get_str: result has invalid len=%ld at count=%ld idx=%ld\n", (long)seen_str_len(result), g_arr_get_str_count, (long)idx);
        fprintf(stderr, "  arr.len=%ld arr.cap=%ld arr.element_size=%ld arr.data=%p\n", (long)a.len, (long)a.cap, (long)a.element_size, a.data);
        fprintf(stderr, "  result.data=%p\n", (void*)seen_str_ptr(&result));
        // Dump raw bytes to see what's actually stored
        fprintf(stderr, "  Raw bytes at idx 0: ");
        for (int i = 0; i < 24 && i < a.element_size; i++) {
            fprintf(stderr, "%02x ", ((unsigned char*)a.data)[i]);
        }
        fprintf(stderr, "\n");
        abort();
    }
    if (seen_str_len(result) > 0 && seen_str_ptr(&result) == NULL) {
        fprintf(stderr, "seen_arr_get_str: result has NULL data with len=%ld at count=%ld idx=%ld\n", (long)seen_str_len(result), g_arr_get_str_count, (long)idx);
        abort();
    }
    return result;
}

// Aligned allocation helpers for SIMD-friendly array data
static inline size_t seen_align_up(size_t n, size_t align) {
    return (n + align - 1) & ~(align - 1);
}

static void* seen_aligned_realloc(void* old, size_t old_size, size_t new_size) {
    void* p = seen_try_aligned_realloc(old, (int64_t)old_size,
        (int64_t)new_size, 32);
    if (!p) {
        fprintf(stderr, "Seen allocation failure: aligned resize from %zu to %zu bytes failed (limit=%lld used=%lld peak=%lld)\n",
            old_size, new_size, (long long)seen_memory_limit_bytes(),
            (long long)seen_memory_used_bytes(),
            (long long)seen_memory_peak_bytes());
        seen_allocation_failure_exit();
    }
    return p;
}

static void* seen_aligned_realloc_array(SeenArray* arr, size_t old_size,
    size_t new_size, int64_t new_cap, const char* context) {
    void* p = seen_array_buffer_try_realloc(arr, (int64_t)old_size,
        (int64_t)new_size);
    if (!p) {
        fprintf(stderr,
            "Seen allocation failure: %s aligned resize from %zu to %zu bytes failed (len=%lld cap=%lld new_cap=%lld elem=%lld limit=%lld used=%lld peak=%lld)\n",
            context ? context : "array grow", old_size, new_size,
            (long long)(arr ? arr->len : -1),
            (long long)(arr ? arr->cap : -1),
            (long long)new_cap,
            (long long)(arr ? arr->element_size : -1),
            (long long)seen_memory_limit_bytes(),
            (long long)seen_memory_used_bytes(),
            (long long)seen_memory_peak_bytes());
        seen_runtime_print_backtrace();
        seen_allocation_failure_exit();
    }
    return p;
}

SeenArray seen_arr_new_str(void) {
    size_t sz = 8 * sizeof(SeenString);
    void* data = seen_try_aligned_realloc(NULL, 0, (int64_t)sz, 32);
    if (!data) seen_oom_abort("seen_arr_new_str", (int64_t)sz);
    // element_size = sizeof(SeenString) = 16 bytes
    SeenArray arr = { 0, 8, sizeof(SeenString), data };
    return arr;
}

SeenArray seen_arr_new_ptr(void) {
    size_t sz = 8 * sizeof(void*);
    void* data = seen_try_aligned_realloc(NULL, 0, (int64_t)sz, 32);
    if (!data) seen_oom_abort("seen_arr_new_ptr", (int64_t)sz);
    SeenArray arr = { 0, 8, sizeof(void*), data };
    return arr;
}

// Heap-allocated versions that return ptr for LLVM ABI compatibility
SeenArray* seen_arr_new_str_ptr(void) {
    SeenArray* arr = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!arr) seen_oom_abort("seen_arr_new_str_ptr header", sizeof(SeenArray));
    size_t sz = 8 * sizeof(SeenString);
    arr->data = seen_owner_try_alloc(arr, (int64_t)sz, 32);
    if (!arr->data) seen_oom_abort("seen_arr_new_str_ptr data", (int64_t)sz);
    arr->len = 0;
    arr->cap = 8;
    arr->element_size = sizeof(SeenString);
    return arr;
}

SeenArray* seen_arr_new_ptr_ptr(void) {
    SeenArray* arr = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!arr) seen_oom_abort("seen_arr_new_ptr_ptr header", sizeof(SeenArray));
    size_t sz = 8 * sizeof(void*);
    arr->data = seen_owner_try_alloc(arr, (int64_t)sz, 32);
    if (!arr->data) seen_oom_abort("seen_arr_new_ptr_ptr data", (int64_t)sz);
    arr->len = 0;
    arr->cap = 8;
    arr->element_size = sizeof(void*);
    return arr;
}

// Create array with custom element_size (for data types like ItemNode)
SeenArray* seen_arr_new_with_size_ptr(int64_t element_size) {
    SeenArray* arr = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!arr) seen_oom_abort("seen_arr_new_with_size_ptr header", sizeof(SeenArray));
    if (element_size <= 0 || element_size > 4096) {
        fprintf(stderr, "seen_arr_new_with_size_ptr: invalid element_size=%ld\n", (long)element_size);
        abort();
    }
    size_t sz = 8 * (size_t)element_size;
    arr->data = seen_owner_try_alloc(arr, (int64_t)sz, 32);
    if (!arr->data) seen_oom_abort("seen_arr_new_with_size_ptr data", (int64_t)sz);
    arr->len = 0;
    arr->cap = 8;
    arr->element_size = element_size;
    return arr;
}

void seen_arr_push_str(SeenArray* arr, SeenString s) {
    // Validate input string
    if (seen_str_len(s) < 0 || seen_str_len(s) > 100000000) {
        fprintf(stderr, "seen_arr_push_str: invalid input string len=%ld\n", (long)seen_str_len(s));
        abort();
    }
    if (seen_str_len(s) > 0 && seen_str_ptr(&s) == NULL) {
        fprintf(stderr, "seen_arr_push_str: NULL data with len=%ld\n", (long)seen_str_len(s));
        abort();
    }
    // Auto-correct element_size: codegen may set 8 (ptr size) for String arrays
    if (arr->element_size != (int64_t)sizeof(SeenString)) {
        arr->element_size = sizeof(SeenString);
    }
    if (arr->len < 0 || arr->cap < 0 || arr->len > arr->cap) {
        fprintf(stderr, "seen_arr_push_str: invalid len/cap (len=%ld cap=%ld)\n", (long)arr->len, (long)arr->cap);
        abort();
    }
    if (arr->len >= arr->cap) {
        // Handle initial capacity of 0
        int64_t new_cap = (arr->cap == 0) ? 8 : arr->cap * 2;
        if (new_cap < arr->cap) {
            fprintf(stderr, "seen_arr_push_str: capacity overflow (cap=%ld)\n", (long)arr->cap);
            abort();
        }
        size_t old_sz = (size_t)arr->cap * sizeof(SeenString);
        arr->data = seen_aligned_realloc_array(arr, old_sz,
            (size_t)new_cap * sizeof(SeenString), new_cap,
            "seen_arr_push_str");
        arr->cap = new_cap;
    }
    // In rc mode the array keeps its own copy of the string.
    if (seen_string_rc_active()) s = seen_str_take(s);
    ((SeenString*)arr->data)[arr->len++] = s;
}

/* Native word collections erase narrow integers and Float32 into the low
 * bits of a word. Mode 1 converts actual native doubles to Float32 instead.
 * memcpy keeps this helper valid for unaligned destination addresses. */
static void seen_array_store_native_word(void* destination, int64_t width,
    int32_t floating, uint64_t word) {
    if (floating) {
        double wide; memcpy(&wide, &word, sizeof(wide));
        float value = (float)wide; memcpy(destination, &value, sizeof(value));
    } else if (width == 1) {
        uint8_t value = (uint8_t)word; memcpy(destination, &value, sizeof(value));
    } else if (width == 2) {
        uint16_t value = (uint16_t)word; memcpy(destination, &value, sizeof(value));
    } else if (width == 4) {
        uint32_t value = (uint32_t)word; memcpy(destination, &value, sizeof(value));
    } else {
        memcpy(destination, &word, sizeof(word));
    }
}

// Native collections store non-String scalars in words. Snapshot consumers
// use the actual Array width; floating selects double-to-Float32 conversion.
SeenArray* seen_arr_repack_words(SeenArray* source, int64_t width, int32_t floating) {
    if (!source || source->element_size != (int64_t)sizeof(uint64_t) ||
        (width != 1 && width != 2 && width != 4 && width != 8) ||
        (floating != 0 && (floating != 1 || width != 4))) {
        fprintf(stderr, "invalid native map snapshot scalar layout\n");
        abort();
    }
    if (width == 8) return source;
    SeenArray* result = seen_arr_new_with_size_ptr(width);
    for (int64_t i = 0; i < source->len; i++) {
        uint64_t word = ((uint64_t*)source->data)[i];
        unsigned char value[sizeof(uint64_t)];
        seen_array_store_native_word(value, width, floating, word);
        seen_arr_insert_from(result, result->len, value, width);
    }
    seen_arr_free(source);
    return result;
}

// Push i64 by value (not pointer) - for Array<Int>
void seen_arr_push_i64(SeenArray* arr, int64_t val) {
    if (arr->element_size < (int64_t)sizeof(int64_t)) {
        fprintf(stderr, "seen_arr_push_i64: element_size too small (%ld)\n", (long)arr->element_size);
        abort();
    }
    if (arr->len < 0 || arr->cap < 0 || arr->len > arr->cap) {
        fprintf(stderr, "seen_arr_push_i64: invalid len/cap (len=%ld cap=%ld)\n", (long)arr->len, (long)arr->cap);
        abort();
    }
    if (arr->len >= arr->cap) {
        int64_t new_cap = (arr->cap == 0) ? 8 : arr->cap * 2;
        if (new_cap < arr->cap) {
            fprintf(stderr, "seen_arr_push_i64: capacity overflow (cap=%ld)\n", (long)arr->cap);
            abort();
        }
        size_t old_sz = (size_t)arr->cap * (size_t)arr->element_size;
        arr->data = seen_aligned_realloc_array(arr, old_sz,
            (size_t)new_cap * (size_t)arr->element_size, new_cap,
            "seen_arr_push_i64");
        arr->cap = new_cap;
    }
    if (arr->element_size == (int64_t)sizeof(int64_t)) {
        ((int64_t*)arr->data)[arr->len++] = val;
    } else {
        // Multi-byte slot: val is a pointer to an inline struct (data type handle).
        // Copy the struct data from the heap object into the array slot so that
        // GEP-based field access on the slot works correctly.
        char* slot = (char*)arr->data + arr->len * arr->element_size;
        if (val != 0) {
            memcpy(slot, (void*)(intptr_t)val, (size_t)arr->element_size);
        } else {
            memset(slot, 0, (size_t)arr->element_size);
        }
        arr->len++;
    }
}

void seen_arr_push_f64(SeenArray* arr, double val) {
    if (!arr) {
        fprintf(stderr, "seen_arr_push_f64: NULL array\n");
        abort();
    }
    if (arr->element_size < (int64_t)sizeof(double)) {
        fprintf(stderr, "seen_arr_push_f64: element_size too small (%ld)\n", (long)arr->element_size);
        abort();
    }
    if (arr->len < 0 || arr->cap < 0 || arr->len > arr->cap) {
        fprintf(stderr, "seen_arr_push_f64: invalid len/cap (len=%ld cap=%ld)\n", (long)arr->len, (long)arr->cap);
        abort();
    }
    if (arr->len >= arr->cap) {
        int64_t new_cap = (arr->cap == 0) ? 8 : arr->cap * 2;
        size_t old_sz = (size_t)arr->cap * (size_t)arr->element_size;
        arr->data = seen_aligned_realloc_array(arr, old_sz,
            (size_t)new_cap * (size_t)arr->element_size, new_cap,
            "seen_arr_push_f64");
        arr->cap = new_cap;
    }
    ((double*)arr->data)[arr->len++] = val;
}

// Move one inline element into typed caller storage. Empty pop leaves the
// caller's zero value intact; shortening len transfers ownership without a
// drop, and stale bytes above len are never visited by array destruction.
void seen_arr_pop_into(SeenArray* arr, void* out, int64_t size) {
    if (!arr || arr->len == 0) return;
    if (!out || !arr->data || size <= 0 || arr->element_size != size ||
        arr->len < 0 || arr->cap < arr->len) {
        fprintf(stderr, "seen_arr_pop_into: invalid element layout\n");
        abort();
    }
    arr->len--;
    memcpy(out, (char*)arr->data + (size_t)arr->len * (size_t)size,
        (size_t)size);
}

int64_t seen_arr_pop_i64(SeenArray* arr) {
    if (!arr || arr->len == 0) return 0;
    arr->len--;
    int64_t* data = (int64_t*)arr->data;
    return data[arr->len];
}

double seen_arr_pop_f64(SeenArray* arr) {
    if (!arr || arr->len == 0) return 0.0;
    arr->len--;
    double* data = (double*)arr->data;
    return data[arr->len];
}

SeenString seen_arr_pop_str(SeenArray* arr) {
    if (!arr || arr->len == 0) { SeenString empty = {0, NULL}; return empty; }
    arr->len--;
    SeenString* data = (SeenString*)arr->data;
    return data[arr->len];
}

// Clear array (reset length to 0 without freeing buffer — reuse allocation)
void seen_arr_clear(SeenArray* arr) {
    if (arr) arr->len = 0;
}

// ---- relocation primitives (Array.insert, remove(i), truncate, reserve,
// tryReserve, drain). Elements move by memmove: a move is a bit copy, so no
// element is duplicated or dropped here. Dropping is the caller's business
// (seen_arr_drop_range) and happens only in automatic-drop programs.

// Grow the buffer so it holds at least `needed` elements. Returns 1 on
// success, 0 when the size overflows or the allocation fails and
// `may_fail` is set (the array is then unchanged).
static int seen_arr_grow_to(SeenArray* arr, int64_t needed, int may_fail,
    const char* context) {
    if (arr->element_size <= 0) arr->element_size = (int64_t)sizeof(int64_t);
    if (needed <= arr->cap) return 1;
    int64_t new_cap = arr->cap < 8 ? 8 : arr->cap;
    while (new_cap < needed) {
        if (new_cap > INT64_MAX / 2) { new_cap = needed; break; }
        new_cap *= 2;
    }
    if (new_cap > INT64_MAX / arr->element_size) {
        if (may_fail) return 0;
        seen_oom_abort(context, new_cap);
    }
    size_t old_sz = (size_t)arr->cap * (size_t)arr->element_size;
    size_t new_sz = (size_t)new_cap * (size_t)arr->element_size;
    if (may_fail) {
        void* p = seen_array_buffer_try_realloc(arr, (int64_t)old_sz,
            (int64_t)new_sz);
        if (!p) return 0;
        arr->data = p;
    } else {
        arr->data = seen_aligned_realloc_array(arr, old_sz, new_sz, new_cap,
            context);
    }
    arr->cap = new_cap;
    return 1;
}

/* Typed Array entry points receive the exact alignment from the concrete
 * LLVM element type. Descriptor layout remains the ordinary 32-byte ABI. */
static int64_t seen_arr_type_alignment(int64_t size, int64_t alignment) {
    if (size <= 0 || alignment <= 0 || (alignment & (alignment - 1)) != 0 ||
        size % alignment != 0) {
        fprintf(stderr, "typed Array: invalid element ABI\n");
        abort();
    }
    return alignment < 32 ? 32 : alignment;
}
static int seen_arr_grow_typed(SeenArray* arr, int64_t needed,
    int64_t alignment, int may_fail) {
    if (!arr || needed < 0 || arr->len < 0 || arr->cap < arr->len) abort();
    alignment = seen_arr_type_alignment(arr->element_size, alignment);
    if (arr->cap > INT64_MAX / arr->element_size) abort();
    if (needed <= arr->cap) return 1;
    int64_t cap = arr->cap < 8 ? 8 : arr->cap;
    while (cap < needed) {
        if (cap > INT64_MAX / 2) { cap = needed; break; }
        cap *= 2;
    }
    if (cap > INT64_MAX / arr->element_size) {
        if (may_fail) return 0;
        seen_oom_abort("typed Array capacity", cap);
    }
    int64_t old_bytes = arr->cap * arr->element_size;
    int64_t bytes = cap * arr->element_size;
    void* data = arr->data ? seen_try_aligned_realloc(arr->data,
        old_bytes, bytes, alignment) : seen_owner_try_alloc(arr, bytes, alignment);
    if (!data) {
        if (may_fail) return 0;
        seen_oom_abort("typed Array growth", bytes);
    }
    arr->data = data;
    arr->cap = cap;
    return 1;
}
SeenArray* seen_arr_new_typed_ptr(int64_t element_size, int64_t alignment) {
    alignment = seen_arr_type_alignment(element_size, alignment);
    if (element_size > INT64_MAX / 8) seen_oom_abort("typed Array stride", element_size);
    SeenArray* arr = seen_value_try_malloc(sizeof(*arr));
    if (!arr) seen_oom_abort("typed Array header", sizeof(*arr));
    *arr = (SeenArray){0, 8, element_size, NULL};
    arr->data = seen_owner_try_alloc(arr, element_size * 8, alignment);
    if (!arr->data) seen_oom_abort("typed Array buffer", element_size * 8);
    return arr;
}
int64_t seen_arr_try_reserve_typed(SeenArray* arr, int64_t additional,
    int64_t alignment) {
    if (!arr) return 0;
    if (additional < 0 || arr->len > INT64_MAX - additional) return 0;
    return seen_arr_grow_typed(arr, arr->len + additional, alignment, 1);
}
void seen_arr_reserve_typed(SeenArray* arr, int64_t additional,
    int64_t alignment) {
    if (!arr || additional <= 0) return;
    if (arr->len > INT64_MAX - additional) seen_oom_abort("typed Array.reserve", additional);
    seen_arr_grow_typed(arr, arr->len + additional, alignment, 0);
}
SeenArray* seen_arr_new_typed_zero(int64_t size, int64_t alignment, int64_t count) {
    if (count < 0 || size <= 0 || count > INT64_MAX / size)
        seen_oom_abort("typed Array.withLength", count);
    SeenArray* arr = seen_arr_new_typed_ptr(size, alignment);
    seen_arr_reserve_typed(arr, count, alignment);
    if (count) memset(arr->data, 0, (size_t)(count * size));
    arr->len = count;
    return arr;
}
SeenArray* seen_arr_new_typed_filled(int64_t size, int64_t alignment,
    int64_t count, const void* value, void (*retain_element)(int64_t)) {
    if (count < 0 || size <= 0 || count > INT64_MAX / size || !value)
        seen_oom_abort("typed Array fill layout", count);
    SeenArray* arr = seen_arr_new_typed_ptr(size, alignment);
    /* Finish all fallible storage operations before acquiring payload counts. */
    seen_arr_reserve_typed(arr, count, alignment);
    for (int64_t i = 0; i < count; ++i) {
        unsigned char* slot = (unsigned char*)arr->data + i * size;
        memcpy(slot, value, (size_t)size);
        if (retain_element) retain_element((int64_t)(intptr_t)slot);
    }
    arr->len = count;
    return arr;
}
void seen_arr_insert_typed(SeenArray* arr, int64_t index, const void* value,
    int64_t size, int64_t alignment) {
    if (!arr || !value || size != arr->element_size) abort();
    if (index < 0 || index > arr->len) seen_bounds_fail(index, arr->len, "typed Array.insert", 0);
    if (arr->len == INT64_MAX) seen_oom_abort("typed Array.insert", arr->len);
    seen_arr_grow_typed(arr, arr->len + 1, alignment, 0);
    unsigned char* slot = (unsigned char*)arr->data + index * size;
    memmove(slot + size, slot, (size_t)((arr->len - index) * size));
    memcpy(slot, value, (size_t)size);
    ++arr->len;
}
int64_t seen_arr_push_typed(SeenArray* arr, const void* value,
    int64_t alignment) {
    if (!arr) abort();
    seen_arr_insert_typed(arr, arr->len, value, arr->element_size, alignment);
    return arr->len;
}
SeenArray* seen_arr_take_typed(SeenArray* arr, int64_t alignment) {
    if (!arr) return NULL;
    alignment = seen_arr_type_alignment(arr->element_size, alignment);
    if (arr->element_size > INT64_MAX / 8) abort();
    SeenArray* out = seen_value_try_malloc(sizeof(*out));
    if (!out) seen_oom_abort("typed Array.drain header", sizeof(*out));
    void* replacement = seen_owner_try_alloc(arr, 8 * arr->element_size, alignment);
    if (!replacement) seen_oom_abort("typed Array.drain buffer", 8 * arr->element_size);
    *out = *arr;
    arr->len = 0;
    arr->cap = 8;
    arr->data = replacement;
    return out;
}
SeenArray* seen_arr_clone_typed(SeenArray* source, int64_t alignment,
    void (*retain_element)(int64_t)) {
    if (!source || source->len < 0 || source->cap < source->len ||
        source->element_size <= 0 || source->cap > INT64_MAX / source->element_size ||
        (source->len && !source->data)) abort();
    SeenArray* out = seen_arr_new_typed_ptr(source->element_size, alignment);
    seen_arr_reserve_typed(out, source->len, alignment);
    if (source->len) memcpy(out->data, source->data,
        (size_t)(source->len * source->element_size));
    out->len = source->len;
    if (retain_element) {
        for (int64_t i = 0; i < out->len; ++i) {
            retain_element((int64_t)(intptr_t)((unsigned char*)out->data +
                i * out->element_size));
        }
    }
    return out;
}
void seen_arr_free_typed(SeenArray* arr, int64_t alignment) {
    if (!arr) return;
    alignment = seen_arr_type_alignment(arr->element_size, alignment);
    if (arr->cap < 0 || arr->cap > INT64_MAX / arr->element_size) abort();
    seen_aligned_buffer_free(arr->data, arr->cap * arr->element_size, alignment);
    arr->data = NULL;
    arr->len = 0;
    arr->cap = 0;
    seen_runtime_free_budgeted(arr, sizeof(*arr));
}

// Open a gap of one element at idx (0 <= idx <= len) and return its address.
static char* seen_arr_open_gap(SeenArray* arr, int64_t idx,
    const char* context) {
    if (!arr) { fprintf(stderr, "%s: NULL array\n", context); abort(); }
    if (idx < 0 || idx > arr->len) seen_bounds_fail(idx, arr->len, context, 0);
    if (arr->len == INT64_MAX) seen_oom_abort(context, arr->len);
    seen_arr_grow_to(arr, arr->len + 1, 0, context);
    char* base = (char*)arr->data;
    size_t es = (size_t)arr->element_size;
    memmove(base + ((size_t)idx + 1) * es, base + (size_t)idx * es,
        (size_t)(arr->len - idx) * es);
    arr->len++;
    return base + (size_t)idx * es;
}

void seen_arr_insert_i64(SeenArray* arr, int64_t idx, int64_t val) {
    char* slot = seen_arr_open_gap(arr, idx, "Array.insert");
    if (arr->element_size == (int64_t)sizeof(int64_t)) {
        memcpy(slot, &val, sizeof(int64_t));
    } else if (val != 0) {
        // Inline struct element: val points at the value to copy in.
        memcpy(slot, (void*)(intptr_t)val, (size_t)arr->element_size);
    } else {
        memset(slot, 0, (size_t)arr->element_size);
    }
}

void seen_arr_insert_f64(SeenArray* arr, int64_t idx, double val) {
    char* slot = seen_arr_open_gap(arr, idx, "Array.insert");
    memcpy(slot, &val, sizeof(double));
}

void seen_arr_insert_str(SeenArray* arr, int64_t idx, SeenString s) {
    char* slot = seen_arr_open_gap(arr, idx, "Array.insert");
    // As seen_arr_push_str: in rc mode the array keeps its own count.
    if (seen_string_rc_active()) s = seen_str_take(s);
    memcpy(slot, &s, sizeof(SeenString));
}

// Close the gap at idx (0 <= idx < len); the removed element was copied out
// by the caller first.
static void seen_arr_close_gap(SeenArray* arr, int64_t idx) {
    char* base = (char*)arr->data;
    size_t es = (size_t)arr->element_size;
    memmove(base + (size_t)idx * es, base + ((size_t)idx + 1) * es,
        (size_t)(arr->len - idx - 1) * es);
    arr->len--;
}

/* Typed relocation never interprets an inline value as a pointer or a word.
 * The compiler spills the value before insert, so opening a gap cannot
 * invalidate the source. Removal transfers the selected owner before moving
 * the tail; stale bytes outside len do not own a second copy. */
void seen_arr_insert_from(SeenArray* arr, int64_t idx, const void* value,
                          int64_t size) {
    if (!arr || !value || size <= 0 || arr->element_size != size ||
        arr->len < 0 || arr->cap < arr->len) {
        fprintf(stderr, "seen_arr_insert_from: invalid element layout\n");
        abort();
    }
    char* slot = seen_arr_open_gap(arr, idx, "Array.insert");
    memcpy(slot, value, (size_t)size);
}

void seen_arr_remove_into(SeenArray* arr, int64_t idx, void* out,
                          int64_t size) {
    if (!arr || idx < 0 || idx >= arr->len) {
        seen_bounds_fail(idx, arr ? arr->len : 0, "Array.remove", 0);
    }
    if (!out || !arr->data || size <= 0 || arr->element_size != size ||
        arr->len < 0 || arr->cap < arr->len) {
        fprintf(stderr, "seen_arr_remove_into: invalid element layout\n");
        abort();
    }
    memcpy(out, (char*)arr->data + (size_t)idx * (size_t)size, (size_t)size);
    seen_arr_close_gap(arr, idx);
}

int64_t seen_arr_remove_at_i64(SeenArray* arr, int64_t idx) {
    if (!arr || idx < 0 || idx >= arr->len) {
        seen_bounds_fail(idx, arr ? arr->len : 0, "Array.remove", 0);
    }
    int64_t val = 0;
    memcpy(&val, (char*)arr->data + (size_t)idx * (size_t)arr->element_size,
        sizeof(int64_t));
    seen_arr_close_gap(arr, idx);
    return val;
}

double seen_arr_remove_at_f64(SeenArray* arr, int64_t idx) {
    int64_t bits = seen_arr_remove_at_i64(arr, idx);
    double val;
    memcpy(&val, &bits, sizeof(double));
    return val;
}

SeenString seen_arr_remove_at_str(SeenArray* arr, int64_t idx) {
    if (!arr || idx < 0 || idx >= arr->len) {
        seen_bounds_fail(idx, arr ? arr->len : 0, "Array.remove", 0);
    }
    SeenString val;
    memcpy(&val, (char*)arr->data + (size_t)idx * sizeof(SeenString),
        sizeof(SeenString));
    seen_arr_close_gap(arr, idx);
    return val;
}

// Shorten to new_len elements (no-op when new_len >= len). The elements
// past new_len are forgotten; automatic drop drops them first through
// seen_arr_drop_range.
void seen_arr_truncate(SeenArray* arr, int64_t new_len) {
    if (!arr) return;
    if (new_len < 0) new_len = 0;
    if (new_len < arr->len) arr->len = new_len;
}

void seen_arr_reserve(SeenArray* arr, int64_t additional) {
    if (!arr || additional <= 0) return;
    if (arr->len > INT64_MAX - additional) seen_oom_abort("Array.reserve", additional);
    seen_arr_grow_to(arr, arr->len + additional, 0, "Array.reserve");
}

// 1 when the capacity now covers len + additional, 0 when the request
// cannot be met (the array is unchanged).
int64_t seen_arr_try_reserve(SeenArray* arr, int64_t additional) {
    if (!arr) return 0;
    if (additional <= 0) return 1;
    if (arr->len > INT64_MAX - additional) return 0;
    return seen_arr_grow_to(arr, arr->len + additional, 1, "Array.tryReserve");
}

// Automatic drop: drop the elements at from..len-1, in ascending order,
// and zero their slots. 8-byte handle elements go through drop_value (a
// type's drop glue); String elements (16 bytes) release their count. Any
// other element width holds no owned handles.
void seen_arr_drop_range(SeenArray* arr, int64_t from,
    void (*drop_value)(int64_t)) {
    if (!arr || !arr->data) return;
    if (from < 0) from = 0;
    if (arr->element_size == (int64_t)sizeof(int64_t) && drop_value) {
        int64_t* data = (int64_t*)arr->data;
        for (int64_t i = from; i < arr->len; i++) {
            int64_t v = data[i];
            data[i] = 0;
            if (v) drop_value(v);
        }
    } else if (arr->element_size == (int64_t)sizeof(SeenString) && !drop_value) {
        SeenString* data = (SeenString*)arr->data;
        for (int64_t i = from; i < arr->len; i++) {
            SeenString s = data[i];
            data[i] = seen_str_make(NULL, 0);
            seen_str_release(s);
        }
    }
}

// Inline aggregate cleanup uses an address callback: even a one-word value
// is storage, not an erased owning handle. The generated callback releases
// members only; it must not free or resize the array being traversed.
void seen_arr_drop_range_typed(SeenArray* arr, int64_t from,
    int64_t element_size, void (*drop_element)(int64_t)) {
    if (!arr || !arr->data || !drop_element) return;
    if (element_size <= 0 || arr->element_size != element_size ||
        arr->len < 0 || arr->len > INT64_MAX / element_size) abort();
    if (from < 0) from = 0;
    for (int64_t i = from; i < arr->len; ++i) {
        unsigned char* slot = (unsigned char*)arr->data + i * element_size;
        drop_element((int64_t)(intptr_t)slot);
        memset(slot, 0, (size_t)element_size);
    }
}

/* The compiler's hidden drain owner retains a consumed-prefix count in its
 * entry frame. On a regional cleanup edge capture its VALUE in region storage;
 * neither the callback nor its arguments may point into a returned frame. */
typedef struct SeenArrayDrainCleanup {
    SeenArray* array;
    int64_t from;
    int64_t element_size;
    int64_t alignment;
    void (*drop_element)(int64_t);
} SeenArrayDrainCleanup;

static void seen_arr_drain_cleanup_body(int64_t word) {
    SeenArrayDrainCleanup* cleanup = (SeenArrayDrainCleanup*)(intptr_t)word;
    seen_arr_drop_range_typed(cleanup->array, cleanup->from,
        cleanup->element_size, cleanup->drop_element);
    seen_arr_free_typed(cleanup->array, cleanup->alignment);
}

void seen_arr_drop_drained_typed(SeenArray* array, int64_t from,
    int64_t element_size, int64_t alignment, void (*drop_element)(int64_t)) {
    if (!array) return;
    if (!drop_element || element_size <= 0 || array->element_size != element_size ||
        from < 0 || from > array->len) abort();
    (void)seen_arr_type_alignment(element_size, alignment);
    SeenRouteRegion* region = seen_route_owner(array);
    if (region) {
        SeenArrayDrainCleanup* cleanup = seen_route_alloc(region, sizeof(*cleanup), 8);
        if (!cleanup) seen_link_raw_oom("regional drain cleanup", sizeof(*cleanup));
        *cleanup = (SeenArrayDrainCleanup){array, from, element_size, alignment, drop_element};
        seen_route_value_finalizer(region, cleanup, seen_arr_drain_cleanup_body);
    } else {
        SeenArrayDrainCleanup cleanup = {array, from, element_size, alignment, drop_element};
        seen_arr_drain_cleanup_body((int64_t)(intptr_t)&cleanup);
    }
}

// Array.drain(): a new array takes the elements and the buffer; the
// receiver is left empty with a new buffer.
SeenArray* seen_arr_take(SeenArray* arr) {
    SeenArray* out = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!out) seen_oom_abort("Array.drain header", sizeof(SeenArray));
    if (!arr) {
        out->len = 0;
        out->cap = 0;
        out->element_size = (int64_t)sizeof(int64_t);
        out->data = NULL;
        return out;
    }
    *out = *arr;
    // The receiver stays usable with a fresh 8-element buffer: the inlined
    // push grows by doubling the capacity, so it must never see capacity 0.
    int64_t element_size = arr->element_size > 0 ? arr->element_size
        : (int64_t)sizeof(int64_t);
    arr->len = 0;
    arr->cap = 8;
    arr->element_size = element_size;
    arr->data = seen_owner_try_alloc(arr, 8 * element_size, 32);
    if (!arr->data) seen_oom_abort("Array.drain buffer", 8 * element_size);
    return out;
}

// Drain iteration: the loop variable now owns element idx. Clear the
// complete element storage, including inline reference-bearing aggregates.
void seen_arr_forget_at(SeenArray* arr, int64_t idx) {
    if (!arr || !arr->data || idx < 0 || idx >= arr->len) return;
    if (arr->element_size <= 0 || idx > INT64_MAX / arr->element_size) abort();
    memset((unsigned char*)arr->data + idx * arr->element_size,
        0, (size_t)arr->element_size);
}

void seen_arr_release(SeenArray* arr) {
    if (!arr) return;
    if (arr->data) {
        int64_t bytes = 0;
        if (arr->cap > 0 && arr->element_size > 0 &&
            arr->cap <= INT64_MAX / arr->element_size) {
            bytes = arr->cap * arr->element_size;
        }
        if (bytes <= 0) bytes = 32;
        seen_runtime_free_aligned_budgeted(arr->data, bytes, 32);
    }
    arr->data = NULL;
    arr->len = 0;
    arr->cap = 0;
}

void seen_arr_release_i64(SeenArray* arr) {
    seen_arr_release(arr);
}

void seen_arr_release_f64(SeenArray* arr) {
    seen_arr_release(arr);
}

void seen_arr_release_str(SeenArray* arr) {
    seen_arr_release(arr);
}

// Array<T>.clone() for element types that copy (scalars and, with
// strings != 0, String: each element copy is a retain in rc mode). The new
// array uses the same header and buffer allocators as Array<T>() and push,
// so automatic drop releases it like any other array.
// `kind`: 1 String elements, 2 immutable objects (each copy takes a count),
// 0 plain bits.
void* seen_arr_clone_value(SeenArray* src, int32_t kind) {
    const int strings = kind == 1;
    int64_t element_size = src && src->element_size > 0 ? src->element_size : 8;
    if (strings) element_size = (int64_t)sizeof(SeenString);
    SeenArray* dst = seen_arr_new_with_size_ptr(element_size);
    if (!src || src->len <= 0 || !src->data) return dst;
    if (src->len > INT64_MAX / element_size) {
        seen_oom_abort("Array clone size overflow", INT64_MAX);
    }
    int64_t bytes = src->len * element_size;
    if (src->len > dst->cap) {
        void* grown = seen_array_buffer_try_realloc(dst,
            dst->cap * element_size, bytes);
        if (!grown) seen_oom_abort("Array clone", bytes);
        dst->data = grown;
        dst->cap = src->len;
    }
    memcpy(dst->data, src->data, (size_t)bytes);
    dst->len = src->len;
    if (strings && seen_string_rc_active()) {
        SeenString* items = (SeenString*)dst->data;
        for (int64_t i = 0; i < dst->len; i++) seen_str_retain(items[i]);
    }
    if (kind == 2) {
        void** items = (void**)dst->data;
        for (int64_t i = 0; i < dst->len; i++) seen_value_retain(items[i]);
    }
    return dst;
}

void seen_arr_free(SeenArray* arr) {
    if (!arr) return;
    seen_arr_release(arr);
    seen_runtime_free_budgeted(arr, (int64_t)sizeof(SeenArray));
}

// ============================================================================
// ByteArray runtime - compact uint8_t storage for ByteArray/ByteBuffer
// ============================================================================

typedef struct {
    uint8_t* data;
    int64_t len;
    int64_t cap;
} SeenByteArray;

static int64_t seen_byte_capacity(int64_t requested) {
    int64_t cap = 16;
    while (cap < requested) {
        if (cap > INT64_MAX / 2) {
            seen_oom_abort("ByteArray capacity overflow", INT64_MAX);
        }
        cap *= 2;
    }
    return cap;
}

bool seen_byte_array_try_reserve(void* handle, int64_t required) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes || required < 0) return false;
    if (required <= bytes->cap) return true;

    int64_t new_cap = bytes->cap > 0 ? bytes->cap : 16;
    while (new_cap < required) {
        if (new_cap > INT64_MAX / 2) return false;
        new_cap *= 2;
    }
    uint8_t* new_data = (uint8_t*)seen_container_try_realloc(bytes,
        bytes->data, bytes->cap, new_cap);
    if (!new_data) return false;
    bytes->data = new_data;
    bytes->cap = new_cap;
    return true;
}

static void seen_byte_array_ensure(SeenByteArray* bytes, int64_t required) {
    if (!bytes) seen_oom_abort("ByteArray missing handle", 0);
    if (!seen_byte_array_try_reserve(bytes, required)) {
        seen_oom_abort("ByteArray grow", required);
    }
}

int64_t seen_byte_array_capacity(void* handle) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    return bytes ? bytes->cap : 0;
}

void* seen_byte_array_new(int64_t capacity) {
    SeenByteArray* bytes = (SeenByteArray*)seen_container_try_alloc(NULL,
        sizeof(SeenByteArray));
    if (!bytes) seen_oom_abort("ByteArray header", sizeof(SeenByteArray));
    bytes->cap = seen_byte_capacity(capacity > 0 ? capacity : 16);
    bytes->len = 0;
    bytes->data = (uint8_t*)seen_container_try_alloc(bytes, bytes->cap);
    if (!bytes->data) seen_oom_abort("ByteArray data", bytes->cap);
    return bytes;
}

int64_t seen_byte_array_len(void* handle) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    return bytes ? bytes->len : 0;
}

void seen_byte_array_clear(void* handle) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (bytes) bytes->len = 0;
}

void seen_byte_array_release(void* handle) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes || seen_container_in_region(bytes)) return;
    if (bytes->data) {
        seen_runtime_free_budgeted(bytes->data, bytes->cap > 0 ? bytes->cap : 1);
    }
    bytes->data = NULL;
    bytes->len = 0;
    bytes->cap = 0;
}

void seen_byte_array_push(void* handle, int64_t value) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    seen_byte_array_ensure(bytes, bytes->len + 1);
    bytes->data[bytes->len++] = (uint8_t)(value & 255);
}

void seen_byte_array_append(void* handle, void* other_handle) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    SeenByteArray* other = (SeenByteArray*)other_handle;
    if (!other || other->len == 0) return;
    seen_byte_array_ensure(bytes, bytes->len + other->len);
    memcpy(bytes->data + bytes->len, other->data, (size_t)other->len);
    bytes->len += other->len;
}

int64_t seen_byte_array_get(void* handle, int64_t index) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes || index < 0 || index >= bytes->len) {
        fprintf(stderr, "PANIC: ByteArray index out of bounds: index=%lld, length=%lld\n", (long long)index, (long long)(bytes ? bytes->len : 0));
        abort();
    }
    return (int64_t)bytes->data[index];
}

void seen_byte_array_set(void* handle, int64_t index, int64_t value) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes || index < 0 || index >= bytes->len) {
        fprintf(stderr, "PANIC: ByteArray index out of bounds: index=%lld, length=%lld\n", (long long)index, (long long)(bytes ? bytes->len : 0));
        abort();
    }
    bytes->data[index] = (uint8_t)(value & 255);
}

void seen_byte_array_fill(void* handle, int64_t value) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes || bytes->len <= 0) return;
    memset(bytes->data, (int)(value & 255), (size_t)bytes->len);
}

void* seen_byte_array_slice(void* handle, int64_t start, int64_t end) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes) return seen_byte_array_new(0);
    seen_bounds_range_check("ByteArray.slice", start, end, bytes->len);
    if (start < 0) start = 0;
    if (end > bytes->len) end = bytes->len;
    if (end < start) end = start;
    int64_t len = end - start;
    SeenByteArray* result = (SeenByteArray*)seen_byte_array_new(len);
    if (len > 0) {
        memcpy(result->data, bytes->data + start, (size_t)len);
        result->len = len;
    }
    return result;
}

void seen_byte_array_reverse(void* handle) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes || bytes->len < 2) return;
    int64_t left = 0;
    int64_t right = bytes->len - 1;
    while (left < right) {
        uint8_t tmp = bytes->data[left];
        bytes->data[left] = bytes->data[right];
        bytes->data[right] = tmp;
        left++;
        right--;
    }
}

SeenArray* seen_byte_array_to_int_array(void* handle) {
    SeenByteArray* bytes = (SeenByteArray*)handle;
    if (!bytes) return seen_arr_new_i64_capacity(0);
    SeenArray* arr = seen_arr_new_i64_capacity(bytes->len);
    int64_t* out = (int64_t*)arr->data;
    for (int64_t i = 0; i < bytes->len; i++) {
        out[i] = (int64_t)bytes->data[i];
    }
    arr->len = bytes->len;
    return arr;
}

// ============================================================================
// Primitive buffer runtime - compact typed storage for numeric hot paths
// ============================================================================

typedef struct {
    void* data;
    int64_t len;
    int64_t cap;
    int64_t elem_size;
} SeenPrimitiveBuffer;

static int64_t seen_primitive_capacity(int64_t requested) {
    int64_t cap = 16;
    while (cap < requested) {
        if (cap > INT64_MAX / 2) {
            seen_oom_abort("PrimitiveBuffer capacity overflow", INT64_MAX);
        }
        cap *= 2;
    }
    return cap;
}

static SeenPrimitiveBuffer* seen_primitive_buffer_new(int64_t capacity,
                                                      int64_t elem_size,
                                                      const char* label) {
    SeenPrimitiveBuffer* buffer =
        (SeenPrimitiveBuffer*)seen_container_try_alloc(NULL,
            (int64_t)sizeof(SeenPrimitiveBuffer));
    if (!buffer) seen_oom_abort(label, (int64_t)sizeof(SeenPrimitiveBuffer));
    buffer->cap = seen_primitive_capacity(capacity > 0 ? capacity : 16);
    buffer->len = 0;
    buffer->elem_size = elem_size;
    int64_t bytes = buffer->cap * elem_size;
    buffer->data = seen_container_try_alloc(buffer, bytes);
    if (!buffer->data) seen_oom_abort(label, bytes);
    return buffer;
}

bool seen_primitive_buffer_try_reserve(void* handle, int64_t required);

static void seen_primitive_buffer_ensure(SeenPrimitiveBuffer* buffer,
                                         int64_t required,
                                         const char* label) {
    if (!buffer) seen_oom_abort(label, 0);
    if (seen_primitive_buffer_try_reserve(buffer, required)) return;
    seen_oom_abort(label, required * buffer->elem_size);
}

bool seen_primitive_buffer_try_reserve(void* handle, int64_t required) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (!buffer || required < 0) return false;
    if (required <= buffer->cap) return true;

    int64_t new_cap = buffer->cap > 0 ? buffer->cap : 16;
    while (new_cap < required) {
        if (new_cap > INT64_MAX / 2) return false;
        new_cap *= 2;
    }
    int64_t old_bytes = buffer->cap * buffer->elem_size;
    int64_t new_bytes = new_cap * buffer->elem_size;
    void* new_data = seen_container_try_realloc(buffer, buffer->data,
        old_bytes, new_bytes);
    if (!new_data) return false;
    buffer->data = new_data;
    buffer->cap = new_cap;
    return true;
}

int64_t seen_primitive_buffer_capacity(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    return buffer ? buffer->cap : 0;
}

void seen_primitive_buffer_release(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (!buffer || seen_container_in_region(buffer)) return;
    if (buffer->data) {
        int64_t bytes = 0;
        if (buffer->cap > 0 && buffer->elem_size > 0 &&
            buffer->cap <= INT64_MAX / buffer->elem_size) {
            bytes = buffer->cap * buffer->elem_size;
        }
        if (bytes <= 0) bytes = 1;
        seen_runtime_free_budgeted(buffer->data, bytes);
    }
    buffer->data = NULL;
    buffer->len = 0;
    buffer->cap = 0;
}

static void seen_primitive_check_index(SeenPrimitiveBuffer* buffer,
                                       int64_t index,
                                       const char* label) {
    if (!buffer || index < 0 || index >= buffer->len) {
        fprintf(stderr, "PANIC: %s index out of bounds: index=%lld, length=%lld\n", label, (long long)index, (long long)(buffer ? buffer->len : 0));
        abort();
    }
}

void* seen_i32_buffer_new(int64_t capacity) {
    return seen_primitive_buffer_new(capacity, (int64_t)sizeof(int32_t), "Int32Buffer");
}

int64_t seen_i32_buffer_len(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    return buffer ? buffer->len : 0;
}

void seen_i32_buffer_clear(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (buffer) buffer->len = 0;
}

void seen_i32_buffer_push(void* handle, int64_t value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (!buffer) seen_oom_abort("Int32Buffer missing handle", 0);
    seen_primitive_buffer_ensure(buffer, buffer->len + 1, "Int32Buffer grow");
    ((int32_t*)buffer->data)[buffer->len++] = (int32_t)value;
}

int64_t seen_i32_buffer_get(void* handle, int64_t index) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Int32Buffer");
    return (int64_t)((int32_t*)buffer->data)[index];
}

void seen_i32_buffer_set(void* handle, int64_t index, int64_t value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Int32Buffer");
    ((int32_t*)buffer->data)[index] = (int32_t)value;
}

void* seen_i64_buffer_new(int64_t capacity) {
    return seen_primitive_buffer_new(capacity, (int64_t)sizeof(int64_t), "Int64Buffer");
}

int64_t seen_i64_buffer_len(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    return buffer ? buffer->len : 0;
}

void seen_i64_buffer_clear(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (buffer) buffer->len = 0;
}

void seen_i64_buffer_push(void* handle, int64_t value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (!buffer) seen_oom_abort("Int64Buffer missing handle", 0);
    seen_primitive_buffer_ensure(buffer, buffer->len + 1, "Int64Buffer grow");
    ((int64_t*)buffer->data)[buffer->len++] = value;
}

int64_t seen_i64_buffer_get(void* handle, int64_t index) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Int64Buffer");
    return ((int64_t*)buffer->data)[index];
}

void seen_i64_buffer_set(void* handle, int64_t index, int64_t value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Int64Buffer");
    ((int64_t*)buffer->data)[index] = value;
}

void* seen_f32_buffer_new(int64_t capacity) {
    return seen_primitive_buffer_new(capacity, (int64_t)sizeof(float), "Float32Buffer");
}

int64_t seen_f32_buffer_len(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    return buffer ? buffer->len : 0;
}

void seen_f32_buffer_clear(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (buffer) buffer->len = 0;
}

void seen_f32_buffer_push(void* handle, double value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (!buffer) seen_oom_abort("Float32Buffer missing handle", 0);
    seen_primitive_buffer_ensure(buffer, buffer->len + 1, "Float32Buffer grow");
    ((float*)buffer->data)[buffer->len++] = (float)value;
}

double seen_f32_buffer_get(void* handle, int64_t index) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Float32Buffer");
    return (double)((float*)buffer->data)[index];
}

void seen_f32_buffer_set(void* handle, int64_t index, double value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Float32Buffer");
    ((float*)buffer->data)[index] = (float)value;
}

static bool seen_i64_array_ensure_capacity(SeenArray* arr, int64_t required) {
    if (!arr || required < 0) return false;
    if (arr->element_size < (int64_t)sizeof(int64_t)) {
        arr->element_size = sizeof(int64_t);
    }
    if (required <= arr->cap) return true;
    int64_t new_cap = arr->cap > 0 ? arr->cap : 8;
    while (new_cap < required) {
        if (new_cap > INT64_MAX / 2) return false;
        new_cap *= 2;
    }
    int64_t old_bytes = arr->cap * arr->element_size;
    int64_t new_bytes = new_cap * arr->element_size;
    void* new_data = seen_array_buffer_try_realloc(arr, old_bytes, new_bytes);
    if (!new_data) return false;
    arr->data = new_data;
    arr->cap = new_cap;
    return true;
}

static uint8_t seen_le_byte_at(SeenArray* bytes, int64_t index) {
    int64_t* data = (int64_t*)bytes->data;
    return (uint8_t)(data[index] & 255);
}

static double seen_f32_decode_le_at(SeenArray* bytes, int64_t offset) {
    uint32_t bits = (uint32_t)seen_le_byte_at(bytes, offset)
        | ((uint32_t)seen_le_byte_at(bytes, offset + 1) << 8)
        | ((uint32_t)seen_le_byte_at(bytes, offset + 2) << 16)
        | ((uint32_t)seen_le_byte_at(bytes, offset + 3) << 24);
    float value = 0.0f;
    memcpy(&value, &bits, sizeof(float));
    return (double)value;
}

bool seen_f32_array_copy_from_le_bytes(SeenArray* bytes,
                                       int64_t offset,
                                       int64_t count,
                                       SeenArray* target) {
    if (!bytes || !target || offset < 0 || count < 0) return false;
    if (bytes->element_size < (int64_t)sizeof(int64_t)) return false;
    if (target->element_size < (int64_t)sizeof(double)) return false;
    if (count > INT64_MAX / 4) return false;
    if (offset > bytes->len || count * 4 > bytes->len - offset) return false;
    if (target->len < count) return false;
    double* out = (double*)target->data;
    for (int64_t i = 0; i < count; i++) {
        out[i] = seen_f32_decode_le_at(bytes, offset + i * 4);
    }
    return true;
}

SeenArray* seen_f32_array_from_le_bytes(SeenArray* bytes,
                                        int64_t offset,
                                        int64_t count) {
    if (!bytes || offset < 0 || count < 0 || count > INT64_MAX / 4
        || bytes->element_size < (int64_t)sizeof(int64_t)
        || offset > bytes->len || count * 4 > bytes->len - offset) {
        return seen_arr_new_filled_double(0, 0.0);
    }
    SeenArray* out = seen_arr_new_filled_double(count, 0.0);
    (void)seen_f32_array_copy_from_le_bytes(bytes, offset, count, out);
    return out;
}

bool seen_f32_array_append_le_bytes(SeenArray* bytes, SeenArray* values) {
    if (!bytes || !values) return false;
    if (bytes->element_size < (int64_t)sizeof(int64_t)) return false;
    if (values->element_size < (int64_t)sizeof(double)) return false;
    if (values->len < 0 || values->len > INT64_MAX / 4) return false;
    int64_t byte_count = values->len * 4;
    if (bytes->len > INT64_MAX - byte_count) return false;
    int64_t start = bytes->len;
    int64_t required = start + byte_count;
    if (!seen_i64_array_ensure_capacity(bytes, required)) return false;
    int64_t* out = (int64_t*)bytes->data;
    double* in = (double*)values->data;
    for (int64_t i = 0; i < values->len; i++) {
        float value = (float)in[i];
        uint32_t bits = 0;
        memcpy(&bits, &value, sizeof(float));
        int64_t base = start + i * 4;
        out[base] = (int64_t)(bits & 255u);
        out[base + 1] = (int64_t)((bits >> 8) & 255u);
        out[base + 2] = (int64_t)((bits >> 16) & 255u);
        out[base + 3] = (int64_t)((bits >> 24) & 255u);
    }
    bytes->len = required;
    return true;
}

SeenArray* seen_f32_array_to_le_bytes(SeenArray* values) {
    SeenArray* bytes = seen_arr_new_with_size_ptr((int64_t)sizeof(int64_t));
    if (!values || values->len <= 0) return bytes;
    if (!seen_i64_array_ensure_capacity(bytes, values->len * 4)) {
        return bytes;
    }
    if (!seen_f32_array_append_le_bytes(bytes, values)) {
        bytes->len = 0;
    }
    return bytes;
}

void* seen_f64_buffer_new(int64_t capacity) {
    return seen_primitive_buffer_new(capacity, (int64_t)sizeof(double), "Float64Buffer");
}

int64_t seen_f64_buffer_len(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    return buffer ? buffer->len : 0;
}

void seen_f64_buffer_clear(void* handle) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (buffer) buffer->len = 0;
}

void seen_f64_buffer_push(void* handle, double value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    if (!buffer) seen_oom_abort("Float64Buffer missing handle", 0);
    seen_primitive_buffer_ensure(buffer, buffer->len + 1, "Float64Buffer grow");
    ((double*)buffer->data)[buffer->len++] = value;
}

double seen_f64_buffer_get(void* handle, int64_t index) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Float64Buffer");
    return ((double*)buffer->data)[index];
}

void seen_f64_buffer_set(void* handle, int64_t index, double value) {
    SeenPrimitiveBuffer* buffer = (SeenPrimitiveBuffer*)handle;
    seen_primitive_check_index(buffer, index, "Float64Buffer");
    ((double*)buffer->data)[index] = value;
}

// Wrapper for malloc with tracking
void* tracked_malloc(size_t size) {
    void* ptr = seen_try_malloc((int64_t)size);
    if (!ptr && size != 0) {
        seen_oom_abort("tracked_malloc", (int64_t)size);
    }
    return ptr;
}

// Generic push for pointer types (e.g., Array<Token>)
void seen_arr_push_ptr(SeenArray* arr, void* p) {
    if (!arr) {
        fprintf(stderr, "seen_arr_push_ptr: NULL array\n");
        abort();
    }
    if (arr->element_size < (int64_t)sizeof(void*)) {
        fprintf(stderr, "seen_arr_push_ptr: element_size too small (%ld)\n", (long)arr->element_size);
        abort();
    }
    if (arr->len < 0 || arr->cap < 0 || arr->len > arr->cap) {
        fprintf(stderr, "seen_arr_push_ptr: invalid len/cap (len=%ld cap=%ld)\n", (long)arr->len, (long)arr->cap);
        abort();
    }
    if (arr->len >= arr->cap) {
        // Handle initial capacity of 0
        int64_t new_cap = (arr->cap == 0) ? 8 : arr->cap * 2;
        if (new_cap < arr->cap) {
            fprintf(stderr, "seen_arr_push_ptr: capacity overflow (cap=%ld)\n", (long)arr->cap);
            abort();
        }
        size_t old_sz = (size_t)arr->cap * (size_t)arr->element_size;
        arr->data = seen_aligned_realloc_array(arr, old_sz,
            (size_t)new_cap * (size_t)arr->element_size, new_cap,
            "seen_arr_push_ptr");
        arr->cap = new_cap;
    }
    if (arr->element_size == (int64_t)sizeof(void*)) {
        ((void**)arr->data)[arr->len++] = p;
    } else {
        // Multi-byte slot: store ptr at beginning, zero rest (bootstrap compatibility)
        char* slot = (char*)arr->data + arr->len * arr->element_size;
        *(void**)slot = p;
        memset(slot + sizeof(void*), 0, (size_t)(arr->element_size - sizeof(void*)));
        arr->len++;
    }
}

// Generic push that copies element using element_size (for data types like ItemNode)
// This is the proper version for inline structs
int64_t Array_push(SeenArray* arr, void* element) {
    if (!arr) return 0;
    if (arr->element_size <= 0 || arr->element_size > 4096) {
        fprintf(stderr, "Array_push: invalid element_size=%ld\n", (long)arr->element_size);
        abort();
    }
    if (arr->len < 0 || arr->cap < 0 || arr->len > arr->cap) {
        fprintf(stderr, "Array_push: invalid len/cap (len=%ld cap=%ld)\n", (long)arr->len, (long)arr->cap);
        abort();
    }
    // Sanity check: element should not be NULL for data types
    if (!element) {
        fprintf(stderr, "Array_push: NULL element\n");
        abort();
    }

    // Ensure capacity
    if (arr->len >= arr->cap) {
        int64_t new_cap = (arr->cap == 0) ? 8 : arr->cap * 2;
        if (new_cap < arr->cap) {
            fprintf(stderr, "Array_push: capacity overflow (cap=%ld)\n", (long)arr->cap);
            abort();
        }
        if ((uint64_t)new_cap > (uint64_t)SIZE_MAX / (uint64_t)arr->element_size) {
            fprintf(stderr, "Array_push: allocation overflow (cap=%ld elem=%ld)\n", (long)new_cap, (long)arr->element_size);
            abort();
        }
        size_t old_size = (size_t)arr->cap * (size_t)arr->element_size;
        size_t new_size = (size_t)new_cap * (size_t)arr->element_size;
        arr->data = seen_aligned_realloc_array(arr, old_size, new_size,
            new_cap, "Array_push");
        arr->cap = new_cap;
    }

    // Copy element using element_size (correct for both data types and pointers)
    // For data types: copies full struct (e.g., 88 bytes for ItemNode)
    // For pointer arrays: element_size is 8, copies 8-byte pointer
    if ((uint64_t)arr->len > (uint64_t)SIZE_MAX / (uint64_t)arr->element_size) {
        fprintf(stderr, "Array_push: offset overflow (len=%ld elem=%ld)\n", (long)arr->len, (long)arr->element_size);
        abort();
    }
    void* dest = (char*)arr->data + (arr->len * arr->element_size);
    memcpy(dest, element, arr->element_size);
    arr->len++;

    return arr->len;  // Return new length
}

// Set element at index (copies element_size bytes)
void Array_set(SeenArray* arr, int64_t index, void* element) {
    /* Fast path: an in-bounds store of a scalar-sized element. Growth, wide
     * elements and every error keep the checked path below. */
    if (__builtin_expect(arr != NULL && element != NULL && index >= 0 &&
                         index < arr->len, 1)) {
        char* slot = (char*)arr->data + index * arr->element_size;
        switch (arr->element_size) {
            case 8: memcpy(slot, element, 8); return;
            case 4: memcpy(slot, element, 4); return;
            case 1: memcpy(slot, element, 1); return;
            case 2: memcpy(slot, element, 2); return;
            case 16: memcpy(slot, element, 16); return;
            default: break;
        }
    }
    if (!arr || !element) {
        fprintf(stderr, "Array_set: invalid args (arr=%p element=%p)\n", (void*)arr, element);
        abort();
    }
    if (arr->element_size <= 0) {
        fprintf(stderr, "Array_set: invalid element_size=%ld\n", (long)arr->element_size);
        abort();
    }
    if (index < 0) {
        fprintf(stderr, "Array_set: index out of bounds (idx=%ld len=%ld)\n", (long)index, (long)arr->len);
        abort();
    }
    if (index == arr->len) {
        (void)Array_push(arr, element);
        return;
    }
    if (index > arr->len) {
        fprintf(stderr, "Array_set: index out of bounds (idx=%ld len=%ld)\n", (long)index, (long)arr->len);
        abort();
    }
    if ((uint64_t)index > (uint64_t)SIZE_MAX / (uint64_t)arr->element_size) {
        fprintf(stderr, "Array_set: offset overflow (idx=%ld elem=%ld)\n", (long)index, (long)arr->element_size);
        abort();
    }
    void* dest = (char*)arr->data + (index * arr->element_size);
    memcpy(dest, element, arr->element_size);
}

// Direct i64 set - avoids alloca in caller (prevents stack overflow in tight loops)
void seen_arr_set_i64(SeenArray* arr, int64_t index, int64_t val) {
    if (arr) SEEN_BOUNDS_STRICT_CHECK("Array", index, arr->len);
    if (!arr || index < 0 || index >= arr->len) return;
    if (arr->element_size == (int64_t)sizeof(int64_t)) {
        ((int64_t*)arr->data)[index] = val;
    } else {
        // Multi-byte slot: val is a pointer to struct data, copy into the slot
        char* slot = (char*)arr->data + index * arr->element_size;
        if (val != 0) {
            memcpy(slot, (void*)(intptr_t)val, (size_t)arr->element_size);
        } else {
            memset(slot, 0, (size_t)arr->element_size);
        }
    }
}

// Bulk array initialization - creates array pre-filled with a value
/* Zero a large block without writing to it. Dropping the whole pages of a
 * private anonymous mapping makes the kernel supply zero pages on first use,
 * which is what calloc relies on for fresh memory: a zero-filled array is then
 * touched once, by its first real writes, instead of twice. Only pages that
 * lie entirely inside the block are dropped; the partial pages at either end
 * are cleared by hand. Any failure falls back to memset. */
#define SEEN_ZERO_FILL_LAZY_BYTES ((size_t)4 << 20)

static void seen_zero_fill(void* data, size_t bytes) {
#if defined(__linux__) && defined(__GLIBC__) && defined(MADV_DONTNEED)
    static size_t page_size;
    /* Only heap blocks: region memory is left to the plain memset. */
    if (bytes >= SEEN_ZERO_FILL_LAZY_BYTES && !seen_route_owner(data)) {
        if (!page_size) {
            long reported = sysconf(_SC_PAGESIZE);
            page_size = reported > 0 ? (size_t)reported : 4096;
        }
        uintptr_t start = (uintptr_t)data;
        uintptr_t end = start + bytes;
        uintptr_t first = (start + page_size - 1) & ~((uintptr_t)page_size - 1);
        uintptr_t last = end & ~((uintptr_t)page_size - 1);
        if (last > first &&
            madvise((void*)first, (size_t)(last - first), MADV_DONTNEED) == 0) {
            if (first > start) memset(data, 0, (size_t)(first - start));
            if (end > last) memset((void*)last, 0, (size_t)(end - last));
            return;
        }
    }
#endif
    memset(data, 0, bytes);
}

SeenArray* seen_arr_new_filled_i64(int64_t count, int64_t value) {
    if (count < 0 || count > INT64_MAX / (int64_t)sizeof(int64_t)) {
        seen_oom_abort("seen_arr_new_filled_i64", count);
    }
    SeenArray* arr = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!arr) seen_oom_abort("seen_arr_new_filled_i64 header", sizeof(SeenArray));
    arr->len = count;
    arr->cap = count < 8 ? 8 : count;
    arr->element_size = sizeof(int64_t);
    size_t sz = (size_t)count * sizeof(int64_t);
    arr->data = seen_owner_try_alloc(arr, arr->cap * (int64_t)sizeof(int64_t), 32);
    if (!arr->data) seen_oom_abort("seen_arr_new_filled_i64 data", (int64_t)sz);
    int64_t* data = (int64_t*)arr->data;
    if (value == 0) {
        seen_zero_fill(data, sz);
        return arr;
    }
    for (int64_t i = 0; i < count; i++) data[i] = value;
    return arr;
}

SeenArray* seen_arr_new_filled_double(int64_t count, double value) {
    if (count < 0 || count > INT64_MAX / (int64_t)sizeof(double)) {
        seen_oom_abort("seen_arr_new_filled_double", count);
    }
    SeenArray* arr = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!arr) seen_oom_abort("seen_arr_new_filled_double header", sizeof(SeenArray));
    arr->len = count;
    arr->cap = count < 8 ? 8 : count;
    arr->element_size = sizeof(double);
    size_t sz = (size_t)count * sizeof(double);
    arr->data = seen_owner_try_alloc(arr, arr->cap * (int64_t)sizeof(double), 32);
    if (!arr->data) seen_oom_abort("seen_arr_new_filled_double data", (int64_t)sz);
    double* data = (double*)arr->data;
    uint64_t value_bits;
    memcpy(&value_bits, &value, sizeof(value_bits));
    if (value_bits == 0) {
        seen_zero_fill(data, sz);
        return arr;
    }
    for (int64_t i = 0; i < count; i++) data[i] = value;
    return arr;
}

// Direct double set - avoids alloca in caller
void seen_arr_set_double(SeenArray* arr, int64_t index, double val) {
    if (arr) SEEN_BOUNDS_STRICT_CHECK("Array", index, arr->len);
    if (!arr || index < 0 || index >= arr->len) return;
    ((double*)arr->data)[index] = val;
}

void seen_arr_set_str(SeenArray* arr, int64_t index, SeenString s) {
    if (arr) SEEN_BOUNDS_STRICT_CHECK("Array", index, arr->len);
    if (!arr || index < 0 || index >= arr->len) return;
    if (arr->element_size != (int64_t)sizeof(SeenString)) {
        arr->element_size = sizeof(SeenString);
    }
    if (seen_string_rc_active()) {
        // Copy the new string before the old one is dropped (a[i] = a[i]).
        // A C-call thunk hands inline strings to the runtime as views into its
        // temporary frame, so store an owned copy rather than the view.
        s = seen_str_take(s);
        seen_str_release(((SeenString*)arr->data)[index]);
    }
    ((SeenString*)arr->data)[index] = s;
}

FrontendDiagnostic* seen_arr_get_diag(SeenArray a, int64_t idx) {
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a.len);
    if (idx < 0 || idx >= a.len) {
        static FrontendDiagnostic empty = { { 0, "" }, 0, 0, { 0, "" }, { 0, "" } };
        return &empty;
    }
    return ((FrontendDiagnostic**)a.data)[idx];
}

// Generic getter for pointer types (arrays of pointers - class types)
void* seen_arr_get_ptr(SeenArray a, int64_t idx) {
    if (a.element_size != (int64_t)sizeof(void*)) {
        fprintf(stderr, "seen_arr_get_ptr: element_size mismatch (%ld)\n", (long)a.element_size);
        abort();
    }
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a.len);
    if (idx < 0 || idx >= a.len) {
        return NULL;
    }
    return ((void**)a.data)[idx];
}

// Generic getter for inline elements (data types stored by value)
// Returns a pointer to the element at the given index, using element_size for offset
void* seen_arr_get_element(SeenArray a, int64_t idx) {
    if (a.element_size <= 0) {
        fprintf(stderr, "seen_arr_get_element: invalid element_size (%ld)\n", (long)a.element_size);
        abort();
    }
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a.len);
    if (idx < 0 || idx >= a.len) {
        return NULL;
    }
    // Calculate offset using element_size for inline structs
    return (char*)a.data + (idx * a.element_size);
}

// Get i64 value from array at index (for @derive(Deserialize))
// Used to deserialize integer/pointer fields from a byte array
int64_t seen_arr_get_i64(SeenArray* arr, int64_t idx) {
    if (!arr) return 0;
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, arr->len);
    if (idx < 0 || idx >= arr->len) return 0;
    // Assume elements are stored as i64 (8 bytes each)
    if (arr->element_size == sizeof(int64_t)) {
        return ((int64_t*)arr->data)[idx];
    }
    // Fallback: read 8 bytes starting at element offset
    return ((int64_t*)((char*)arr->data + idx * arr->element_size))[0];
}

int64_t seen_arr_length(SeenArray a) {
    return a.len;
}

int64_t seen_arr_length_ptr(SeenArray* a) {
    if (!a) return 0;
    return a->len;
}

int64_t seen_arr_data_ptr(SeenArray* arr) {
    if (!arr) return 0;
    return (int64_t)(arr->data);
}

// Pointer-based array accessor variants (avoid struct-by-value ABI issues)
SeenString seen_arr_get_str_ptr(SeenArray* a, int64_t idx) {
    static SeenString empty = { 0, "" };
    if (!a) return empty;
    // Note: codegen may set element_size=8 for String arrays; harmless
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a->len);
    if (idx < 0 || idx >= a->len) {
        return empty;
    }
    return ((SeenString*)a->data)[idx];
}

FrontendDiagnostic* seen_arr_get_diag_ptr(SeenArray* a, int64_t idx) {
    static FrontendDiagnostic empty = { { 0, "" }, 0, 0, { 0, "" }, { 0, "" } };
    if (!a) return &empty;
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a->len);
    if (idx < 0 || idx >= a->len) {
        return &empty;
    }
    return ((FrontendDiagnostic**)a->data)[idx];
}

void* seen_arr_get_ptr_ptr(SeenArray* a, int64_t idx) {
    if (!a) return NULL;
    if (a->element_size != (int64_t)sizeof(void*)) {
        fprintf(stderr, "seen_arr_get_ptr_ptr: element_size mismatch (%ld) at idx=%ld, array len=%ld cap=%ld\n",
                (long)a->element_size, (long)idx, (long)a->len, (long)a->cap);
        fprintf(stderr, "  Expected element_size=8 (ptr) but got %ld\n", (long)a->element_size);
        fprintf(stderr, "  This may indicate an Array<String> (16 bytes) or other non-pointer array\n");
        fprintf(stderr, "  being accessed as if it were an Array of pointers.\n");
        abort();
    }
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a->len);
    if (idx < 0 || idx >= a->len) {
        return NULL;
    }
    return ((void**)a->data)[idx];
}

void* seen_arr_get_element_ptr(SeenArray* a, int64_t idx) {
    if (!a) return NULL;
    if (a->element_size <= 0) {
        fprintf(stderr, "seen_arr_get_element_ptr: invalid element_size (%ld)\n", (long)a->element_size);
        abort();
    }
    SEEN_BOUNDS_STRICT_CHECK("Array", idx, a->len);
    if (idx < 0 || idx >= a->len) {
        return NULL;
    }
    return (char*)a->data + (idx * a->element_size);
}

// ============================================================================
// String Functions (implementations for LLVM backend linking)
// ============================================================================

SeenString seen_cstr_to_str(const char* s) {
    SeenString result = { strlen(s), (char*)s };
    // A view of C memory has no header: in rc mode it becomes a copy.
    if (seen_string_rc_active()) {
        return seen_runtime_copy_string_slice(s, seen_str_len(result), "seen_cstr_to_str");
    }
    return result;
}

// Convert SeenString to null-terminated C string (malloc'd copy)
char* seen_str_to_cstr(SeenString s) {
    char* buf = (char*)malloc(seen_str_len(s) + 1);
    if (buf) {
        seen_allocation_observe(1, 0, buf, seen_str_len(s) + 1, 2);
        memcpy(buf, seen_str_ptr(&s), seen_str_len(s));
        buf[seen_str_len(s)] = '\0';
    }
    return buf;
}

void seen_cstr_free(void* value) {
    free(value);
}

int64_t seen_str_length(SeenString s) {
    return seen_str_len(s);
}

int64_t seen_length(SeenString s) {
#ifdef SEEN_RUNTIME_DEBUG_COUNTERS
    g_length_count++;
#endif
    return seen_str_len(s);
}

SeenString seen_substring(SeenString s, int64_t start, int64_t end) {
#ifdef SEEN_RUNTIME_DEBUG_COUNTERS
    g_substring_count++;
    if (g_substring_count % 1000000 == 0) {
        seen_debug_print_counters();
    }
#endif
    // Validate input string
    if (seen_str_len(s) < 0 || seen_str_len(s) > 100000000) {
        fprintf(stderr, "[RUNTIME ERROR] seen_substring: invalid string len=%ld\n", (long)seen_str_len(s));
        fprintf(stderr, "  s.data=%p start=%ld end=%ld\n", (void*)seen_str_ptr(&s), (long)start, (long)end);
        abort();
    }
    if (seen_str_len(s) > 0 && seen_str_ptr(&s) == NULL) {
        fprintf(stderr, "[RUNTIME ERROR] seen_substring: NULL data with len=%ld\n", (long)seen_str_len(s));
        abort();
    }
    seen_bounds_range_check("String.substring", start, end, seen_str_len(s));
    if (start < 0) start = 0;
    if (end > seen_str_len(s)) end = seen_str_len(s);
    if (start >= end) {
        SeenString empty = { 0, "" };
        return empty;
    }
    int64_t newlen = end - start;
    SeenStringShort small = { { 0 } };
    char* newdata = seen_string_open_pool(&small, newlen, "seen_substring");
    memcpy(newdata, seen_str_ptr(&s) + start, newlen);
    newdata[newlen] = 0;
    return seen_string_close(&small, newdata, newlen);
}

SeenString seen_str_concat_ss(SeenString a, SeenString b) {
    // Handle zero-initialized strings (NULL data with len=0 is a valid empty string)
    if (seen_str_ptr(&a) == NULL && seen_str_len(a) == 0 && seen_str_ptr(&b) == NULL && seen_str_len(b) == 0) {
        SeenString result = { 0, (char*)"" };
        return result;
    }
    if (seen_str_ptr(&a) == NULL && seen_str_len(a) == 0) {
        return seen_string_return_input(b);
    }
    if (seen_str_ptr(&b) == NULL && seen_str_len(b) == 0) {
        return seen_string_return_input(a);
    }
    // Non-zero length with NULL data is a real error
    if (seen_str_ptr(&a) == NULL || seen_str_ptr(&b) == NULL) {
        fprintf(stderr, "[RUNTIME ERROR] seen_str_concat_ss: NULL data pointer with non-zero length!\n");
        fprintf(stderr, "  a.len=%" PRId64 ", a.data=%p\n", seen_str_len(a), seen_str_ptr(&a));
        fprintf(stderr, "  b.len=%" PRId64 ", b.data=%p\n", seen_str_len(b), seen_str_ptr(&b));
        fflush(stderr);
#if !defined(_WIN32) && !defined(__ANDROID__)
        seen_runtime_release_backtrace_reserve();
        void* bt[20];
        int nptrs = backtrace(bt, 20);
        backtrace_symbols_fd(bt, nptrs, 2);
#endif
        abort();
    }
    const int64_t left = seen_str_len(a);
    const int64_t right = seen_str_len(b);
    if (left < 0 || right < 0 || left > INT64_MAX - right - 1) {
        seen_oom_abort("seen_str_concat_ss length overflow", INT64_MAX);
    }
    SeenStringShort small = { { 0 } };
    char* newdata = seen_string_open_pool(&small, left + right,
        "seen_str_concat_ss");
    memcpy(newdata, seen_str_ptr(&a), (size_t)left);
    memcpy(newdata + left, seen_str_ptr(&b), (size_t)right);
    newdata[left + right] = 0;
    return seen_string_close(&small, newdata, left + right);
}

/* Two digits per division through a 200-byte pair table (defined with the
 * StringBuilder formatters below); INT64_MIN is formatted without overflow. */
static inline int seen_sb_format_i64(char* out, int64_t value);

SeenString seen_int_to_string(int64_t n) {
    char local[32];
    int length = seen_sb_format_i64(local, n);
    local[length] = '\0';
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open_pool(&small, length, "seen_int_to_string");
    memcpy(buf, local, (size_t)length + 1);
    return seen_string_close(&small, buf, length);
}

SeenString seen_float_to_string(double f) {
    char local[64];
    int length = snprintf(local, sizeof(local), "%.6g", f);
    if (length < 0 || length >= (int)sizeof(local)) {
        seen_oom_abort("seen_float_to_string formatting", length);
    }
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open_pool(&small, length, "seen_float_to_string");
    memcpy(buf, local, (size_t)length + 1);
    return seen_string_close(&small, buf, length);
}

SeenString seen_bool_to_string(bool b) {
    if (seen_string_rc_active()) {
        SEEN_STATIC_STRING(seen_true_text, "true");
        SEEN_STATIC_STRING(seen_false_text, "false");
        SeenString text = { b ? 4 : 5,
            (char*)(b ? seen_true_text.data : seen_false_text.data) };
        return text;
    }
    if (b) {
        SeenString result = { 4, "true" };
        return result;
    } else {
        SeenString result = { 5, "false" };
        return result;
    }
}

static SeenString seen_char_to_str_with_allocator(int64_t c, bool pool_owned) {
    // Convert a Unicode code point to a UTF-8 string while preserving the
    // public heap-allocation contract unless explicit pool ownership is asked.
    char local[8];
    char* buf = local;
    int len = 0;
    if (c < 0x80) {
        buf[0] = (char)c;
        len = 1;
    } else if (c < 0x800) {
        buf[0] = (char)(0xC0 | (c >> 6));
        buf[1] = (char)(0x80 | (c & 0x3F));
        len = 2;
    } else if (c < 0x10000) {
        buf[0] = (char)(0xE0 | (c >> 12));
        buf[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (c & 0x3F));
        len = 3;
    } else {
        buf[0] = (char)(0xF0 | (c >> 18));
        buf[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        buf[2] = (char)(0x80 | ((c >> 6) & 0x3F));
        buf[3] = (char)(0x80 | (c & 0x3F));
        len = 4;
    }
    buf[len] = '\0';
    SeenStringShort small = { { 0 } };
    char* owned = pool_owned
        ? seen_string_open_pool(&small, len, "seen_char_to_owned_string")
        : seen_string_open(&small, len, "seen_char_to_str");
    memcpy(owned, local, (size_t)len + 1);
    return seen_string_close(&small, owned, len);
}

SeenString seen_uint_to_string(uint64_t n) {
    char local[32];
    int length = snprintf(local, sizeof(local), "%" PRIu64, n);
    if (length < 0 || length >= (int)sizeof(local)) {
        seen_oom_abort("seen_uint_to_string formatting", length);
    }
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open_pool(&small, length, "seen_uint_to_string");
    memcpy(buf, local, (size_t)length + 1);
    return seen_string_close(&small, buf, length);
}

SeenString seen_char_to_str(int64_t c) {
    return seen_char_to_str_with_allocator(c, false);
}

SeenString seen_char_to_owned_string(int64_t c) {
    return seen_char_to_str_with_allocator(c, true);
}

int64_t seen_char_at(SeenString s, int64_t index) {
    // Get UTF-8 character code point at codepoint index (not byte index)
    if (index < 0) {
        return 0;
    }

    const unsigned char* data = (const unsigned char*)seen_str_ptr(&s);
    int64_t codepoint_idx = 0;
    int64_t byte_idx = 0;

    // ASCII bytes are one code point each: skip whole words of them at once.
    while (codepoint_idx + 8 <= index && byte_idx + 8 <= seen_str_len(s)) {
        uint64_t word;
        memcpy(&word, data + byte_idx, sizeof(word));
        if (word & 0x8080808080808080ull) break;
        byte_idx += 8;
        codepoint_idx += 8;
    }

    // Iterate through UTF-8 codepoints until we reach the desired index
    while (byte_idx < seen_str_len(s) && codepoint_idx < index) {
        unsigned char c = data[byte_idx];

        // Determine byte length of this UTF-8 character
        if ((c & 0x80) == 0) {
            byte_idx += 1;  // 1-byte (ASCII)
        } else if ((c & 0xE0) == 0xC0) {
            byte_idx += 2;  // 2-byte
        } else if ((c & 0xF0) == 0xE0) {
            byte_idx += 3;  // 3-byte
        } else if ((c & 0xF8) == 0xF0) {
            byte_idx += 4;  // 4-byte
        } else {
            // Invalid UTF-8 sequence, skip byte
            byte_idx += 1;
        }
        codepoint_idx++;
    }

    if (byte_idx >= seen_str_len(s)) {
        return 0;  // Out of bounds
    }

    // Decode the UTF-8 codepoint at byte_idx
    unsigned char c = data[byte_idx];

    if ((c & 0x80) == 0) {
        // 1-byte ASCII
        return (int64_t)c;
    } else if ((c & 0xE0) == 0xC0 && byte_idx + 1 < seen_str_len(s)) {
        // 2-byte
        int64_t cp = ((c & 0x1F) << 6) | (data[byte_idx + 1] & 0x3F);
        return cp;
    } else if ((c & 0xF0) == 0xE0 && byte_idx + 2 < seen_str_len(s)) {
        // 3-byte
        int64_t cp = ((c & 0x0F) << 12) |
                     ((data[byte_idx + 1] & 0x3F) << 6) |
                     (data[byte_idx + 2] & 0x3F);
        return cp;
    } else if ((c & 0xF8) == 0xF0 && byte_idx + 3 < seen_str_len(s)) {
        // 4-byte
        int64_t cp = ((c & 0x07) << 18) |
                     ((data[byte_idx + 1] & 0x3F) << 12) |
                     ((data[byte_idx + 2] & 0x3F) << 6) |
                     (data[byte_idx + 3] & 0x3F);
        return cp;
    }

    // Invalid UTF-8, return replacement character
    return 0xFFFD;
}

// Get the raw byte at a specific byte index (used by lexer for byte-level scanning)
int64_t seen_byte_at(SeenString s, int64_t byte_idx) {
    if (byte_idx < 0 || byte_idx >= seen_str_len(s)) {
        return 0;
    }
    return (int64_t)(unsigned char)seen_str_ptr(&s)[byte_idx];
}

// Checked String.charAt(): index counts code points. Fails when the index is
// negative or not below the string's code point count.
int64_t seen_char_at_checked(SeenString s, int64_t index, const char* file, int64_t line) {
    const unsigned char* data = (const unsigned char*)seen_str_ptr(&s);
    int64_t codepoint_idx = 0;
    int64_t byte_idx = 0;
    if (index >= 0) {
        while (byte_idx < seen_str_len(s) && codepoint_idx < index) {
            unsigned char c = data[byte_idx];
            if ((c & 0x80) == 0) byte_idx += 1;
            else if ((c & 0xE0) == 0xC0) byte_idx += 2;
            else if ((c & 0xF0) == 0xE0) byte_idx += 3;
            else if ((c & 0xF8) == 0xF0) byte_idx += 4;
            else byte_idx += 1;
            codepoint_idx++;
        }
    }
    if (index < 0 || byte_idx >= seen_str_len(s)) {
        seen_bounds_fail(index, seen_utf8_codepoint_count(s), file, line);
    }
    return seen_char_at(s, index);
}

// String.byteAt() method - byte-level access (generated by old stage1_frozen as @String_byteAt)
// This is an alias for seen_byte_at when stage1_frozen's generic method dispatch is used.
int64_t String_byteAt(SeenString s, int64_t byte_idx) {
    return seen_byte_at(s, byte_idx);
}

// Get the number of UTF-8 codepoints (characters) in a string
int64_t seen_string_length_codepoints(SeenString s) {
    return seen_utf8_codepoint_count(s);
}

int64_t Char_toInt(int64_t c) {
    // Char is already stored as i64 code point, so this is identity
    return c;
}

// Create a string from an integer character code (Unicode code point)
// This provides JavaScript-like String.fromCharCode functionality
SeenString String_fromCharCode(int64_t code) {
    return seen_char_to_str(code);
}

// ============================================================================
// Char Classification & Conversion (ASCII)
// ============================================================================

int64_t Char_isDigit(int64_t c) {
    return (c >= '0' && c <= '9') ? 1 : 0;
}

int64_t Char_isAlpha(int64_t c) {
    return ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ? 1 : 0;
}

int64_t Char_isAlphanumeric(int64_t c) {
    return (Char_isAlpha(c) || Char_isDigit(c)) ? 1 : 0;
}

int64_t Char_isUpperCase(int64_t c) {
    return (c >= 'A' && c <= 'Z') ? 1 : 0;
}

int64_t Char_isLowerCase(int64_t c) {
    return (c >= 'a' && c <= 'z') ? 1 : 0;
}

int64_t Char_isWhitespace(int64_t c) {
    return (c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
            c == 11 || c == 12 || c == 160) ? 1 : 0;
}

int64_t Char_toUpperCase(int64_t c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    return c;
}

int64_t Char_toLowerCase(int64_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    return c;
}

// ============================================================================
// String Case Conversion, Parsing & Utilities
// ============================================================================

SeenString String_toUpperCase(SeenString s) {
    if (seen_str_len(s) == 0) return s;
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open(&small, seen_str_len(s), "String_toUpperCase");
    for (int64_t i = 0; i < seen_str_len(s); i++) {
        unsigned char c = (unsigned char)seen_str_ptr(&s)[i];
        buf[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : (char)c;
    }
    buf[seen_str_len(s)] = '\0';
    return seen_string_close(&small, buf, seen_str_len(s));
}

SeenString String_toLowerCase(SeenString s) {
    if (seen_str_len(s) == 0) return s;
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open(&small, seen_str_len(s), "String_toLowerCase");
    for (int64_t i = 0; i < seen_str_len(s); i++) {
        unsigned char c = (unsigned char)seen_str_ptr(&s)[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
    }
    buf[seen_str_len(s)] = '\0';
    return seen_string_close(&small, buf, seen_str_len(s));
}

int64_t String_toInt(SeenString s) {
    if (seen_str_len(s) == 0 || !seen_str_ptr(&s)) return 0;
    // Null-terminate for strtoll
    char buf[32];
    int64_t copylen = seen_str_len(s) < 31 ? seen_str_len(s) : 31;
    memcpy(buf, seen_str_ptr(&s), copylen);
    buf[copylen] = '\0';
    char* end;
    long long val = strtoll(buf, &end, 10);
    if (end == buf) return 0; // no digits parsed
    return (int64_t)val;
}

double String_toFloat(SeenString s) {
    if (seen_str_len(s) == 0 || !seen_str_ptr(&s)) return 0.0;
    char buf[64];
    int64_t copylen = seen_str_len(s) < 63 ? seen_str_len(s) : 63;
    memcpy(buf, seen_str_ptr(&s), copylen);
    buf[copylen] = '\0';
    char* end;
    double val = strtod(buf, &end);
    if (end == buf) return 0.0;
    return val;
}

SeenString String_reverse(SeenString s) {
    if (seen_str_len(s) <= 1) return seen_string_return_input(s);
    // Reverse code points, not bytes: each UTF-8 sequence keeps its order.
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open(&small, seen_str_len(s), "String_reverse");
    int64_t byte_idx = 0;
    while (byte_idx < seen_str_len(s)) {
        int64_t ch_len = seen_utf8_char_len((unsigned char)seen_str_ptr(&s)[byte_idx]);
        if (ch_len > seen_str_len(s) - byte_idx) ch_len = seen_str_len(s) - byte_idx;
        memcpy(buf + (seen_str_len(s) - byte_idx - ch_len), seen_str_ptr(&s) + byte_idx, (size_t)ch_len);
        byte_idx += ch_len;
    }
    buf[seen_str_len(s)] = '\0';
    return seen_string_close(&small, buf, seen_str_len(s));
}

int64_t String_isEmpty(SeenString s) {
    return (seen_str_len(s) == 0) ? 1 : 0;
}

int64_t String_count(SeenString s, SeenString needle) {
    if (seen_str_len(needle) == 0 || seen_str_len(needle) > seen_str_len(s)) return 0;
    int64_t count = 0;
    for (int64_t i = 0; i <= seen_str_len(s) - seen_str_len(needle); i++) {
        if (memcmp(seen_str_ptr(&s) + i, seen_str_ptr(&needle), seen_str_len(needle)) == 0) {
            count++;
            i += seen_str_len(needle) - 1; // non-overlapping
        }
    }
    return count;
}

SeenString String_replace(SeenString s, SeenString old, SeenString replacement) {
    if (seen_str_len(old) == 0 || seen_str_len(s) == 0) {
        SeenStringShort small = { { 0 } };
        char* copy = seen_string_open(&small, seen_str_len(s), "String_replace copy");
        if (seen_str_len(s) > 0) memcpy(copy, seen_str_ptr(&s), seen_str_len(s));
        copy[seen_str_len(s)] = '\0';
        return seen_string_close(&small, copy, seen_str_len(s));
    }
    // Count occurrences first to allocate exact size
    int64_t count = 0;
    for (int64_t i = 0; i <= seen_str_len(s) - seen_str_len(old); i++) {
        if (memcmp(seen_str_ptr(&s) + i, seen_str_ptr(&old), seen_str_len(old)) == 0) {
            count++;
            i += seen_str_len(old) - 1;
        }
    }
    int64_t delta = seen_str_len(replacement) - seen_str_len(old);
    if (count != 0 && (delta > 0 && count > (INT64_MAX - seen_str_len(s)) / delta)) {
        seen_oom_abort("String_replace size overflow", seen_str_len(s));
    }
    int64_t newLen = seen_str_len(s) + count * delta;
    if (newLen < 0) seen_oom_abort("String_replace size overflow", newLen);
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open(&small, newLen, "String_replace");
    int64_t pos = 0;
    for (int64_t i = 0; i < seen_str_len(s); ) {
        if (i <= seen_str_len(s) - seen_str_len(old) && memcmp(seen_str_ptr(&s) + i, seen_str_ptr(&old), seen_str_len(old)) == 0) {
            if (seen_str_len(replacement) > 0) memcpy(buf + pos, seen_str_ptr(&replacement), seen_str_len(replacement));
            pos += seen_str_len(replacement);
            i += seen_str_len(old);
        } else {
            buf[pos++] = seen_str_ptr(&s)[i++];
        }
    }
    buf[newLen] = '\0';
    return seen_string_close(&small, buf, newLen);
}

/* text.repeat(times): `times` copies of text; times <= 0 gives "". */
SeenString seen_str_repeat(SeenString text, int64_t times) {
    if (times <= 0 || seen_str_len(text) <= 0) {
        SeenStringShort small = { { 0 } };
        char* empty = seen_string_open(&small, 0, "String.repeat");
        empty[0] = '\0';
        return seen_string_close(&small, empty, 0);
    }
    if (times > INT64_MAX / seen_str_len(text)) {
        seen_oom_abort("String.repeat size overflow", times);
    }
    int64_t newLen = seen_str_len(text) * times;
    SeenStringShort small = { { 0 } };
    char* buf = seen_string_open(&small, newLen, "String.repeat");
    for (int64_t i = 0; i < times; i++) {
        memcpy(buf + i * seen_str_len(text), seen_str_ptr(&text), (size_t)seen_str_len(text));
    }
    buf[newLen] = '\0';
    return seen_string_close(&small, buf, newLen);
}

int64_t Int_unwrap(int64_t val) {
    // Unwrap for Int - just identity since Int is non-optional
    return val;
}

void* Optional_unwrap(void* ptr) {
    // Unwrap for optional pointer types - return the pointer
    // In a full implementation, this would check for null and panic
    return ptr;
}

// Option<T>.unwrap() specialized implementations
// Option struct layout: { hasValue: i8, value: T } with potential padding
// For Bool: { i8, i8 } where value is at offset 1
bool __seen_nullable_unwrap_bool(void* option) {
    if (!option) {
        fprintf(stderr, "Option_unwrap_bool: called on null\n");
        abort();
    }
    // Check hasValue field (first byte)
    uint8_t* ptr = (uint8_t*)option;
    if (!ptr[0]) {
        fprintf(stderr, "Option_unwrap_bool: called on None\n");
        abort();
    }
    // Return value field (second byte interpreted as bool)
    return ptr[1] != 0;
}

int64_t __seen_nullable_unwrap_int(void* option) {
    if (!option) {
        fprintf(stderr, "Option_unwrap_int: called on null\n");
        abort();
    }
    // Option<Int> layout: { hasValue: i8, padding: 7 bytes, value: i64 }
    uint8_t* ptr = (uint8_t*)option;
    if (!ptr[0]) {
        fprintf(stderr, "Option_unwrap_int: called on None\n");
        abort();
    }
    // Value is at offset 8 (after hasValue + padding)
    return *(int64_t*)(ptr + 8);
}

SeenString __seen_nullable_unwrap_string(void* option) {
    if (!option) {
        fprintf(stderr, "Option_unwrap_string: called on null\n");
        abort();
    }
    // Option<String> layout: { hasValue: i8, padding: 7 bytes, value: SeenString }
    uint8_t* ptr = (uint8_t*)option;
    if (!ptr[0]) {
        fprintf(stderr, "Option_unwrap_string: called on None\n");
        abort();
    }
    // Value is at offset 8 (after hasValue + padding)
    return *(SeenString*)(ptr + 8);
}

// Unwrap float from Option<Float>
double __seen_nullable_unwrap_float(void* option) {
    if (!option) {
        fprintf(stderr, "Option_unwrap_float: called on null\n");
        abort();
    }
    // Option<Float> layout: { hasValue: i8, padding: 7 bytes, value: double }
    uint8_t* ptr = (uint8_t*)option;
    if (!ptr[0]) {
        fprintf(stderr, "Option_unwrap_float: called on None\n");
        abort();
    }
    // Value is at offset 8 (after hasValue + padding)
    return *(double*)(ptr + 8);
}

// Unwrap boxed class type from Option<T> where T is a class
// Used for Vec, Map, HashMap, Result, and custom classes
// Returns the boxed i64 pointer value
int64_t __seen_nullable_unwrap_boxed(void* option) {
    if (!option) {
        fprintf(stderr, "Option_unwrap_boxed: called on null\n");
        abort();
    }
    // Option<T> layout for class types: { hasValue: i8, padding: 7 bytes, value: i64 }
    uint8_t* ptr = (uint8_t*)option;
    if (!ptr[0]) {
        fprintf(stderr, "Option_unwrap_boxed: called on None\n");
        abort();
    }
    // Value is at offset 8 (after hasValue + padding)
    return *(int64_t*)(ptr + 8);
}

void* __seen_nullable_unwrap(void* option) {
    if (!option) {
        fprintf(stderr, "Option_unwrap: called on null\n");
        abort();
    }
    // Generic Option unwrap - assumes value is a pointer at offset 8
    uint8_t* ptr = (uint8_t*)option;
    if (!ptr[0]) {
        fprintf(stderr, "Option_unwrap: called on None\n");
        abort();
    }
    return *(void**)(ptr + 8);
}

// Nullable String unwrap: String? (i64 pointer-or-null) -> String
// Nullable strings are stored as i64 where:
// - 0 means null
// - non-zero is a pointer to a heap-allocated SeenString struct
SeenString String_unwrap(int64_t nullable_str) {
    if (nullable_str == 0) {
        fprintf(stderr, "String_unwrap: called on null\n");
        abort();
    }
    // The i64 is a pointer to a SeenString struct on the heap
    SeenString* str_ptr = (SeenString*)nullable_str;
    return *str_ptr;
}

static int64_t seen_string_index_of_bytes(SeenString text, SeenString needle, int64_t start) {
    if (start < 0) start = 0;
    if (seen_str_len(needle) == 0) {
        if (start > seen_str_len(text)) return seen_str_len(text);
        return start;
    }
    if (!seen_str_ptr(&text) || !seen_str_ptr(&needle) || seen_str_len(text) < 0 || seen_str_len(needle) < 0) return -1;
    if (seen_str_len(needle) > seen_str_len(text) || start > seen_str_len(text) - seen_str_len(needle)) return -1;

    if (seen_str_len(needle) == 1) {
        const void* found = memchr(seen_str_ptr(&text) + start, seen_str_ptr(&needle)[0],
            (size_t)(seen_str_len(text) - start));
        if (!found) return -1;
        return (int64_t)((const char*)found - seen_str_ptr(&text));
    }

    const char first = seen_str_ptr(&needle)[0];
    int64_t scan = start;
    int64_t last = seen_str_len(text) - seen_str_len(needle);
    while (scan <= last) {
        const void* found = memchr(seen_str_ptr(&text) + scan, first,
            (size_t)(last - scan + 1));
        if (!found) return -1;
        scan = (int64_t)((const char*)found - seen_str_ptr(&text));
        if (memcmp(seen_str_ptr(&text) + scan + 1, seen_str_ptr(&needle) + 1,
                   (size_t)(seen_str_len(needle) - 1)) == 0) {
            return scan;
        }
        scan++;
    }
    return -1;
}

bool seen_string_starts_with_fast(SeenString text, SeenString prefix) {
    if (seen_str_len(prefix) > seen_str_len(text)) return false;
    if (seen_str_len(prefix) < 0 || seen_str_len(text) < 0 || !seen_str_ptr(&text) || !seen_str_ptr(&prefix)) return false;
    return memcmp(seen_str_ptr(&text), seen_str_ptr(&prefix), seen_str_len(prefix)) == 0;
}

bool seen_string_ends_with_fast(SeenString text, SeenString suffix) {
    if (seen_str_len(suffix) > seen_str_len(text)) return false;
    if (seen_str_len(suffix) < 0 || seen_str_len(text) < 0 || !seen_str_ptr(&text) || !seen_str_ptr(&suffix)) return false;
    return memcmp(seen_str_ptr(&text) + seen_str_len(text) - seen_str_len(suffix), seen_str_ptr(&suffix), seen_str_len(suffix)) == 0;
}

int64_t seen_string_index_of_fast(SeenString text, SeenString needle, int64_t start) {
    return seen_string_index_of_bytes(text, needle, start);
}

int64_t seen_string_last_index_of_fast(SeenString text, SeenString needle) {
    if (seen_str_len(needle) == 0) return seen_str_len(text);
    if (!seen_str_ptr(&text) || !seen_str_ptr(&needle) || seen_str_len(text) < 0 || seen_str_len(needle) < 0) return -1;
    if (seen_str_len(needle) > seen_str_len(text)) return -1;

    if (seen_str_len(needle) == 1) {
        for (int64_t i = seen_str_len(text) - 1; i >= 0; i--) {
            if (seen_str_ptr(&text)[i] == seen_str_ptr(&needle)[0]) return i;
        }
        return -1;
    }

    int64_t index = seen_str_len(text) - seen_str_len(needle);
    while (index >= 0) {
        if (seen_str_ptr(&text)[index] == seen_str_ptr(&needle)[0] &&
            memcmp(seen_str_ptr(&text) + index + 1, seen_str_ptr(&needle) + 1,
                   (size_t)(seen_str_len(needle) - 1)) == 0) {
            return index;
        }
        index--;
    }
    return -1;
}

bool seen_string_contains_fast(SeenString text, SeenString needle) {
    return seen_string_index_of_bytes(text, needle, 0) >= 0;
}

bool seen_text_startsWith(SeenString text, SeenString prefix) {
    return seen_string_starts_with_fast(text, prefix);
}

bool seen_text_endsWith(SeenString text, SeenString suffix) {
    return seen_string_ends_with_fast(text, suffix);
}

bool seen_text_contains(SeenString text, SeenString needle) {
    return seen_string_contains_fast(text, needle);
}

bool startsWith(SeenString text, SeenString prefix) {
    return seen_text_startsWith(text, prefix);
}

bool endsWith(SeenString text, SeenString suffix) {
    return seen_text_endsWith(text, suffix);
}

bool contains(SeenString text, SeenString needle) {
    return seen_text_contains(text, needle);
}

bool seen_str_eq_ss(SeenString a, SeenString b) {
    const SeenStringWords left = seen_str_words(a);
    const SeenStringWords right = seen_str_words(b);
    if (left.first == right.first && left.last == right.last) return true;
    if ((int64_t)(left.last & right.last) < 0) return false;
    const int64_t length = seen_str_len(a);
    if (length != seen_str_len(b)) return false;
    if (length == 0) return true;
    return memcmp(seen_str_ptr(&a), seen_str_ptr(&b), (size_t)length) == 0;
}

bool seen_str_ne_ss(SeenString a, SeenString b) {
    return !seen_str_eq_ss(a, b);
}

// Byte-wise lexicographic order: negative, zero or positive. A proper prefix
// orders before the longer string.
int64_t seen_str_compare(SeenString a, SeenString b) {
    int64_t shorter = seen_str_len(a) < seen_str_len(b) ? seen_str_len(a) : seen_str_len(b);
    if (shorter > 0) {
        int order = memcmp(seen_str_ptr(&a), seen_str_ptr(&b), (size_t)shorter);
        if (order != 0) return order < 0 ? -1 : 1;
    }
    if (seen_str_len(a) == seen_str_len(b)) return 0;
    return seen_str_len(a) < seen_str_len(b) ? -1 : 1;
}

bool seen_arr_contains_str(SeenArray* arr, SeenString needle) {
    if (!arr) return false;
    for (int64_t i = 0; i < arr->len; i++) {
        SeenString current = ((SeenString*)arr->data)[i];
        if (seen_str_eq_ss(current, needle)) return true;
    }
    return false;
}

bool seen_arr_contains_i64(SeenArray* arr, int64_t needle) {
    if (!arr) return false;
    for (int64_t i = 0; i < arr->len; i++) {
        int64_t current = 0;
        if (arr->element_size == (int64_t)sizeof(int64_t)) {
            current = ((int64_t*)arr->data)[i];
        } else {
            current = ((int64_t*)((char*)arr->data + i * arr->element_size))[0];
        }
        if (current == needle) return true;
    }
    return false;
}

/* Array<T>.indexOf / contains / sort for the element layouts the compiler
 * lowers them for (typechecker contract: Int-word, Float, String). The
 * element width is read from the descriptor; any other width is a compiler
 * bug and stops instead of reading the wrong bytes. */
static void seen_arr_require_width(SeenArray* arr, int64_t width,
    const char* operation) {
    if (arr && arr->element_size != width) {
        fprintf(stderr, "panic: %s: Array element width %lld, expected %lld\n",
            operation, (long long)arr->element_size, (long long)width);
        abort();
    }
}

int64_t seen_arr_index_of_i64(SeenArray* arr, int64_t needle) {
    if (!arr) return -1;
    seen_arr_require_width(arr, (int64_t)sizeof(int64_t), "indexOf");
    const int64_t* data = (const int64_t*)arr->data;
    for (int64_t i = 0; i < arr->len; i++) {
        if (data[i] == needle) return i;
    }
    return -1;
}

int64_t seen_arr_index_of_f64(SeenArray* arr, double needle) {
    if (!arr) return -1;
    seen_arr_require_width(arr, (int64_t)sizeof(double), "indexOf");
    const double* data = (const double*)arr->data;
    for (int64_t i = 0; i < arr->len; i++) {
        if (data[i] == needle) return i;
    }
    return -1;
}

int64_t seen_arr_index_of_str(SeenArray* arr, SeenString needle) {
    if (!arr) return -1;
    seen_arr_require_width(arr, (int64_t)sizeof(SeenString), "indexOf");
    const SeenString* data = (const SeenString*)arr->data;
    for (int64_t i = 0; i < arr->len; i++) {
        if (seen_str_eq_ss(data[i], needle)) return i;
    }
    return -1;
}

static int seen_arr_compare_i64(const void* left, const void* right) {
    int64_t a = *(const int64_t*)left;
    int64_t b = *(const int64_t*)right;
    return (a > b) - (a < b);
}

/* Ascending; NaN sorts after every number so the order is total. */
static int seen_arr_compare_f64(const void* left, const void* right) {
    double a = *(const double*)left;
    double b = *(const double*)right;
    int aNaN = a != a;
    int bNaN = b != b;
    if (aNaN || bNaN) return aNaN - bNaN;
    return (a > b) - (a < b);
}

/* Byte-wise (UTF-8 code point) order; a proper prefix sorts first. */
static int seen_arr_compare_str(const void* left, const void* right) {
    const SeenString* a = (const SeenString*)left;
    const SeenString* b = (const SeenString*)right;
    int64_t shorter = seen_str_len(*a) < seen_str_len(*b) ? seen_str_len(*a) : seen_str_len(*b);
    int order = shorter > 0 ? memcmp(seen_str_ptr(a), seen_str_ptr(b), (size_t)shorter) : 0;
    if (order != 0) return order;
    return (seen_str_len(*a) > seen_str_len(*b)) - (seen_str_len(*a) < seen_str_len(*b));
}

void seen_arr_sort_i64(SeenArray* arr) {
    if (!arr || arr->len < 2) return;
    seen_arr_require_width(arr, (int64_t)sizeof(int64_t), "sort");
    qsort(arr->data, (size_t)arr->len, sizeof(int64_t), seen_arr_compare_i64);
}

void seen_arr_sort_f64(SeenArray* arr) {
    if (!arr || arr->len < 2) return;
    seen_arr_require_width(arr, (int64_t)sizeof(double), "sort");
    qsort(arr->data, (size_t)arr->len, sizeof(double), seen_arr_compare_f64);
}

/* Moves the String descriptors only; no count changes hands. */
void seen_arr_sort_str(SeenArray* arr) {
    if (!arr || arr->len < 2) return;
    seen_arr_require_width(arr, (int64_t)sizeof(SeenString), "sort");
    qsort(arr->data, (size_t)arr->len, sizeof(SeenString), seen_arr_compare_str);
}

// ============================================================================
// Print Functions
// ============================================================================

void println_cstr(const char* s) {
    printf("%s\n", s);
}

// Every byte of the text, a NUL included. Lock the stream across the payload
// and trailing newline so concurrent threads (e.g. parallel_for) never
// interleave a line's body with another thread's newline.
static void seen_write_text(FILE* stream, SeenString s, int newline) {
    size_t length = (size_t)seen_str_len(s);
#ifdef _WIN32
    _lock_file(stream);
#else
    flockfile(stream);
#endif
    if (length) fwrite(seen_str_ptr(&s), 1, length, stream);
    if (newline) fputc('\n', stream);
#ifdef _WIN32
    _unlock_file(stream);
#else
    funlockfile(stream);
#endif
}

void println_str(SeenString s) {
    seen_write_text(stdout, s, 1);
}

void println(SeenString s) {
    seen_write_text(stdout, s, 1);
    fflush(stdout);
}

void print(SeenString s) {
    seen_write_text(stdout, s, 0);
    fflush(stdout);
}

void eprintln(SeenString s) {
    seen_write_text(stderr, s, 1);
}

void eprint(SeenString s) {
    seen_write_text(stderr, s, 0);
}

// ============================================================================
// StringBuilder Implementation (LLVM pointer-based calling convention)
//
// A builder is one growable contiguous byte buffer. The handle keeps its
// historical 16-byte shape { SeenArray* parts; int64_t totalLength } because
// compiled Seen code allocates and reads it directly. `parts` is a byte array
// (element_size == 1): its len is the authoritative length, its cap the size
// of the allocation, and totalLength mirrors len after every runtime call. The
// bytes start SEEN_SB_PREFIX bytes in, behind the non-owning view marker.
// Appends copy into the buffer with amortised doubling, numbers are formatted
// in place, clear() keeps the capacity, and seen_sb_view() exposes the bytes
// without copying.
// ============================================================================

#define SEEN_SB_MIN_CAPACITY 64
/* The bytes start SEEN_SB_PREFIX bytes into the allocation, which keeps them
 * 32-byte aligned and leaves the 8-byte word right in front of them for the
 * value-string header: a view of the buffer carries the non-owning marker, so
 * copying or dropping it in a refcounted program is a no-op. `cap` counts the
 * whole allocation, so seen_arr_release frees it like any array buffer. */
#define SEEN_SB_PREFIX 32

static inline char* seen_sb_data(SeenArray* buf) {
    return (char*)buf->data + SEEN_SB_PREFIX;
}

/* Bytes that can still be appended, keeping one for the terminator. */
static inline int64_t seen_sb_room(SeenArray* buf) {
    return buf->cap - SEEN_SB_PREFIX - buf->len;
}

static inline void seen_sb_mark_view(SeenArray* buf) {
    seen_str_mark_view_buffer(seen_sb_data(buf));
}

static void seen_sb_release_data(void* data, int64_t bytes) {
    if (!data) return;
    /* A region-owned buffer is released with its region. */
    if (seen_route_owner(data)) return;
    seen_runtime_free_aligned_budgeted(data, bytes > 0 ? bytes : 32, 32);
}

static int64_t seen_sb_grown_capacity(int64_t cap, int64_t required) {
    int64_t next = SEEN_SB_PREFIX + SEEN_SB_MIN_CAPACITY;
    if (cap >= SEEN_SB_PREFIX + SEEN_SB_MIN_CAPACITY) {
        next = cap > INT64_MAX / 2 ? INT64_MAX : cap * 2;
    }
    return next < required ? required : next;
}

/* Reserve room for `extra` more bytes plus a terminator, so that a view never
 * has to reallocate. `alias` may point into text that lives in this very
 * buffer (a builder appended to itself); the rebased pointer is returned.
 * (Returned rather than updated through a pointer, so that callers keep it in
 * a register: an address-taken local costs a stack slot and a canary.) */
__attribute__((cold, noinline))
static const char* seen_sb_grow(SeenArray* buf, int64_t extra, const char* alias) {
    if (extra < 0 || buf->len < 0 || buf->cap < 0 ||
        INT64_MAX - SEEN_SB_PREFIX - buf->len - 1 < extra) {
        seen_oom_abort("StringBuilder length overflow", INT64_MAX);
    }
    int64_t required = SEEN_SB_PREFIX + buf->len + extra + 1;
    if (required <= buf->cap && buf->data) return alias;
    int64_t new_cap = seen_sb_grown_capacity(buf->cap, required);
    int64_t alias_offset = -1;
    if (alias && buf->data) {
        uintptr_t base = (uintptr_t)buf->data;
        uintptr_t address = (uintptr_t)alias;
        if (address >= base && address - base < (uintptr_t)buf->cap) {
            alias_offset = (int64_t)(address - base);
        }
    }
    void* data = seen_array_buffer_try_realloc(buf, buf->cap, new_cap);
    if (!data) seen_oom_abort("StringBuilder grow", new_cap);
    buf->data = data;
    buf->cap = new_cap;
    seen_sb_mark_view(buf);
    return alias_offset >= 0 ? (const char*)data + alias_offset : alias;
}

/* Turn an array of string parts into a byte buffer in place. A builder made
 * from a class literal, or by code written for the old representation,
 * carries such an array (16-byte elements); it is flattened once and
 * continues as bytes. */
__attribute__((cold, noinline))
static SeenArray* seen_sb_adopt_parts(SeenArray* buf) {
    SeenString* parts = (SeenString*)buf->data;
    int64_t count = parts && buf->len > 0 ? buf->len : 0;
    int64_t total = 0;
    for (int64_t i = 0; i < count; i++) {
        if (seen_str_len(parts[i]) <= 0) continue;
        if (!seen_str_ptr(&parts[i]) || INT64_MAX - 1 - total < seen_str_len(parts[i])) {
            fprintf(stderr, "StringBuilder: invalid string part\n");
            abort();
        }
        total += seen_str_len(parts[i]);
    }
    int64_t old_bytes = 0;
    if (buf->cap > 0 && buf->element_size > 0 &&
        buf->cap <= INT64_MAX / buf->element_size) {
        old_bytes = buf->cap * buf->element_size;
    }
    char* data = NULL;
    int64_t cap = 0;
    if (total > 0) {
        cap = seen_sb_grown_capacity(0, SEEN_SB_PREFIX + total + 1);
        data = (char*)seen_owner_try_alloc(buf, cap, 32);
        if (!data) seen_oom_abort("StringBuilder flatten", cap);
        seen_str_mark_view_buffer(data + SEEN_SB_PREFIX);
        char* write = data + SEEN_SB_PREFIX;
        for (int64_t i = 0; i < count; i++) {
            if (seen_str_len(parts[i]) <= 0) continue;
            memcpy(write, seen_str_ptr(&parts[i]), (size_t)seen_str_len(parts[i]));
            write += seen_str_len(parts[i]);
        }
    }
    // An old String parts array owns its stored counts in RC programs.
    // They have been copied into bytes and must be released before discarding
    // the old array buffer. Compatibility parts remain borrowed headers.
    if (buf->element_size == (int64_t)sizeof(SeenString) && seen_string_rc_active()) {
        for (int64_t i = 0; i < count; ++i) seen_str_release(parts[i]);
    }
    seen_sb_release_data(buf->data, old_bytes);
    buf->data = data;
    buf->len = total;
    buf->cap = cap;
    buf->element_size = 1;
    return buf;
}

__attribute__((cold, noinline))
static SeenArray* seen_sb_adopt_buffer(StringBuilder* sb) {
    SeenArray* buf = sb->parts;
    if (!buf) {
        buf = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
        if (!buf) seen_oom_abort("StringBuilder buffer header", sizeof(SeenArray));
        buf->len = 0;
        buf->cap = 0;
        buf->element_size = 1;
        buf->data = NULL;
        sb->parts = buf;
    } else {
        seen_sb_adopt_parts(buf);
    }
    sb->totalLength = buf->len;
    return buf;
}

static inline SeenArray* seen_sb_buffer(StringBuilder* sb) {
    SeenArray* buf = sb->parts;
    if (__builtin_expect(buf != NULL && buf->element_size == 1, 1)) return buf;
    return seen_sb_adopt_buffer(sb);
}

/* An empty Array<UInt8> (a builder written as a class literal) has no prefix
 * yet; its first growth adds it. Any other byte array is already a builder
 * buffer. */

/* The byte buffer behind a `parts` handle passed in from Seen code. */
static inline SeenArray* seen_sb_bytes(SeenArray* buf) {
    if (__builtin_expect(buf == NULL, 0)) {
        fprintf(stderr, "StringBuilder: missing buffer\n");
        abort();
    }
    if (__builtin_expect(buf->element_size == 1, 1)) return buf;
    return seen_sb_adopt_parts(buf);
}

/* Pointer to `extra` writable bytes at the end of the buffer. */
static inline char* seen_sb_tail(SeenArray* buf, int64_t extra) {
    if (__builtin_expect(extra >= seen_sb_room(buf), 0)) {
        (void)seen_sb_grow(buf, extra, NULL);
    }
    return seen_sb_data(buf) + buf->len;
}

/* Short appends dominate (keys, punctuation, numbers): copy up to 16 bytes
 * with two overlapping moves instead of a call into the C library. */
static inline void seen_sb_copy(char* out, const char* data, int64_t len) {
    if (len <= 16) {
        if (len >= 8) {
            uint64_t head, tail;
            memcpy(&head, data, 8);
            memcpy(&tail, data + len - 8, 8);
            memcpy(out, &head, 8);
            memcpy(out + len - 8, &tail, 8);
        } else if (len >= 4) {
            uint32_t head, tail;
            memcpy(&head, data, 4);
            memcpy(&tail, data + len - 4, 4);
            memcpy(out, &head, 4);
            memcpy(out + len - 4, &tail, 4);
        } else if (len > 0) {
            out[0] = data[0];
            out[len >> 1] = data[len >> 1];
            out[len - 1] = data[len - 1];
        }
        return;
    }
    memcpy(out, data, (size_t)len);
}

static inline int64_t seen_sb_append_bytes(SeenArray* buf, const char* data,
                                           int64_t len) {
    if (__builtin_expect(len >= seen_sb_room(buf), 0)) {
        data = seen_sb_grow(buf, len, data);
    }
    seen_sb_copy(seen_sb_data(buf) + buf->len, data, len);
    buf->len += len;
    return buf->len;
}

static void* seen_sb_new(int64_t capacity) {
    StringBuilder* sb = (StringBuilder*)seen_pool_alloc(sizeof(StringBuilder));
    if (!sb) seen_oom_abort("StringBuilder_new", sizeof(StringBuilder));
    sb->parts = NULL;
    sb->totalLength = 0;
    SeenArray* buf = seen_sb_adopt_buffer(sb);
    if (capacity < SEEN_SB_MIN_CAPACITY - 1) capacity = SEEN_SB_MIN_CAPACITY - 1;
    (void)seen_sb_grow(buf, capacity, NULL);
    return sb;
}

// Direct body registered once with the owning region. It is deliberately
// separate from the public entry so a regional cleanup never defers itself.
static void seen_sb_free_body(int64_t handle) {
    StringBuilder* sb = (StringBuilder*)(intptr_t)handle;
    SeenArray* parts = sb->parts;
    sb->parts = NULL;
    sb->totalLength = 0;
    if (parts) {
        if (parts->element_size == (int64_t)sizeof(SeenString) &&
            seen_string_rc_active()) {
            SeenString* strings = (SeenString*)parts->data;
            while (parts->len > 0) {
                SeenString item = strings[--parts->len];
                strings[parts->len] = seen_str_make(NULL, 0);
                seen_str_release(item);
            }
        }
        seen_arr_free(parts);
    }
    seen_pool_free(sb, (int64_t)sizeof(StringBuilder));
}

void seen_sb_free(void* handle) {
    if (!handle) return;
    if (seen_region_defer_drop(handle, seen_sb_free_body)) return;
    seen_sb_free_body((int64_t)(intptr_t)handle);
}

void seen_sb_free_owned(int64_t handle) {
    seen_sb_free((void*)(intptr_t)handle);
}

// Allocate a StringBuilder on the heap and return pointer
void* StringBuilder_new(void) {
    return seen_sb_new(0);
}

// Allocate a StringBuilder with room for `cap` bytes
void* StringBuilder_new_with_capacity(int64_t cap) {
    return seen_sb_new(cap > 0 ? cap : 0);
}

// Append text to StringBuilder, returns 0 for LLVM compatibility
int64_t StringBuilder_append(void* s, SeenString str) {
    StringBuilder* sb = (StringBuilder*)s;
    if (__builtin_expect(!sb || seen_str_len(str) <= 0 || !seen_str_ptr(&str), 0)) return 0;
    sb->totalLength = seen_sb_append_bytes(seen_sb_buffer(sb), seen_str_ptr(&str), seen_str_len(str));
    return 0;
}

// StringBuilder.view(): the builder's bytes as a non-owning string, no copy.
// The word in front of the bytes carries the view marker, so retain/release
// skip it and a consumer that keeps it takes an owned copy (safety/values).
// Weak so that, where the Seen-level str.string method is compiled, that
// definition (the same view) wins.
SEEN_WEAK SeenString StringBuilder_view(void* s) {
    StringBuilder* sb = (StringBuilder*)s;
    SeenString empty = { 0, "" };
    if (!sb) return empty;
    return seen_sb_view(seen_sb_buffer(sb));
}

// Convert StringBuilder to an independent pool-owned string
SeenString StringBuilder_toString(void* s) {
    StringBuilder* sb = (StringBuilder*)s;
    SeenArray* buf = seen_sb_buffer(sb);
    int64_t len = buf->len > 0 ? buf->len : 0;
    SeenStringShort small = { { 0 } };
    char* data = seen_string_open_pool(&small, len, "StringBuilder_toString");
    if (len > 0) memcpy(data, seen_sb_data(buf), (size_t)len);
    data[len] = 0;
    return seen_string_close(&small, data, len);
}

/* Legacy part arrays (16-byte string elements) are still accepted by the
 * flatten entry points; a builder's own buffer is a byte array. */
static int64_t seen_sb_parts_total(SeenArray* parts, const char* context) {
    int64_t total = 0;
    if (!parts || !parts->data) return 0;
    if (parts->element_size == 1) return parts->len > 0 ? parts->len : 0;
    for (int64_t i = 0; i < parts->len; i++) {
        SeenString part = ((SeenString*)parts->data)[i];
        if (seen_str_len(part) <= 0) continue;
        if (!seen_str_ptr(&part)) {
            fprintf(stderr, "%s: invalid part\n", context);
            abort();
        }
        if (INT64_MAX - 1 - total < seen_str_len(part)) seen_oom_abort(context, INT64_MAX);
        total += seen_str_len(part);
    }
    return total;
}

static void seen_sb_parts_copy(SeenArray* parts, char* write) {
    if (!parts || !parts->data) return;
    if (parts->element_size == 1) {
        if (parts->len > 0) memcpy(write, seen_sb_data(parts), (size_t)parts->len);
        return;
    }
    for (int64_t i = 0; i < parts->len; i++) {
        SeenString part = ((SeenString*)parts->data)[i];
        if (seen_str_len(part) <= 0) continue;
        memcpy(write, seen_str_ptr(&part), (size_t)seen_str_len(part));
        write += seen_str_len(part);
    }
}

SeenString seen_string_builder_flatten(SeenArray* parts, int64_t totalLength) {
    (void)totalLength;
    int64_t total = seen_sb_parts_total(parts, "StringBuilder flatten");
    if (total <= 0) return seen_cstr_to_str("");
    /* Seen code owns the result: headered in rc mode (a bare malloc made
     * the count read land before the buffer, as __FileError's did). */
    SeenStringShort small = { { 0 } };
    char* data = seen_string_open(&small, total, "StringBuilder flatten");
    seen_sb_parts_copy(parts, data);
    data[total] = 0;
    return seen_string_close(&small, data, total);
}

// Build JSON-owned string storage. This always returns a distinct pool-owned
// allocation, including for an empty builder, so a caller can release it
// deterministically with seen_string_release_owned.
SeenString seen_string_builder_flatten_owned(SeenArray* parts, int64_t totalLength) {
    (void)totalLength;
    int64_t total = seen_sb_parts_total(parts,
        "seen_string_builder_flatten_owned");
    SeenStringShort small = { { 0 } };
    char* data = seen_string_open_pool(&small, total,
        "owned StringBuilder flatten");
    seen_sb_parts_copy(parts, data);
    data[total] = 0;
    return seen_string_close(&small, data, total);
}

SeenString seen_string_clone_owned(SeenString value) {
    if (seen_str_len(value) < 0 || (seen_str_len(value) > 0 && !seen_str_ptr(&value))) {
        fprintf(stderr, "seen_string_clone_owned: invalid source string\n");
        abort();
    }
    SeenStringShort small = { { 0 } };
    char* data = seen_string_open_pool(&small, seen_str_len(value),
        "owned string clone");
    if (seen_str_len(value) > 0) {
        memcpy(data, seen_str_ptr(&value), (size_t)seen_str_len(value));
    }
    data[seen_str_len(value)] = 0;
    return seen_string_close(&small, data, seen_str_len(value));
}

SeenString seen_string_view_bytes(const uint8_t* data, int64_t length) {
    SeenString result = {0, NULL};
    if (length < 0 || (length > 0 && data == NULL)) {
        return result;
    }
    result = seen_str_make((const char*)data, length);
    // Views are copies in rc mode: the copy owns its own count, so it can
    // never outlive the buffer it was read from.
    if (seen_string_rc_active()) {
        return seen_runtime_copy_string_slice((const char*)data, length,
            "seen_string_view_bytes");
    }
    return result;
}

void seen_string_release_owned(SeenString value) {
    if (seen_str_len(value) < 0 || seen_str_len(value) == INT64_MAX || !seen_str_ptr(&value)) {
        fprintf(stderr, "seen_string_release_owned: invalid owned string\n");
        abort();
    }
    if (seen_string_rc_active()) {
        seen_str_release(value);
        return;
    }
    seen_pool_free(seen_str_ptr(&value), seen_str_len(value) + 1);
}

bool StringBuilder_writeToFile_impl(void* s, SeenString path) {
    StringBuilder* sb = (StringBuilder*)s;
    if (!sb || seen_str_len(path) < 0 || !seen_str_ptr(&path)) return false;
    SeenArray* buf = seen_sb_buffer(sb);

    char* cpath = (char*)seen_try_malloc(seen_str_len(path) + 1);
    if (!cpath) return false;
    memcpy(cpath, seen_str_ptr(&path), (size_t)seen_str_len(path));
    cpath[seen_str_len(path)] = 0;

    FILE* f = fopen(cpath, "w");
    seen_runtime_free_budgeted(cpath, seen_str_len(path) + 1);
    if (!f) return false;

    if (buf->len > 0 &&
        fwrite(seen_sb_data(buf), 1, (size_t)buf->len, f) != (size_t)buf->len) {
        fclose(f);
        return false;
    }
    return fclose(f) == 0;
}

SEEN_WEAK bool StringBuilder_writeToFile(void* s, SeenString path) {
    return StringBuilder_writeToFile_impl(s, path);
}

// Get length of StringBuilder. Reads only the handle (see the declared
// memory(argmem: read) attribute in ir_decl_runtime.seen).
int64_t StringBuilder_length(void* s) {
    StringBuilder* sb = (StringBuilder*)s;
    return sb->totalLength;
}

// Clear StringBuilder: drop the contents, keep the capacity
void StringBuilder_clear_impl(void* s) {
    StringBuilder* sb = (StringBuilder*)s;
    if (!sb) return;
    SeenArray* buf = sb->parts;
    if (__builtin_expect(!buf || buf->element_size != 1, 0)) {
        /* Old-style part array: nothing worth flattening, just retag it. */
        if (buf) {
            buf->len = 0;
        }
        buf = seen_sb_adopt_buffer(sb);
    }
    buf->len = 0;
    sb->totalLength = 0;
}

static const char seen_sb_digit_pairs[201] =
    "00010203040506070809101112131415161718192021222324"
    "25262728293031323334353637383940414243444546474849"
    "50515253545556575859606162636465666768697071727374"
    "75767778798081828384858687888990919293949596979899";

static inline int seen_sb_u64_digits(uint64_t value) {
    int digits = 1;
    for (;;) {
        if (value < 10) return digits;
        if (value < 100) return digits + 1;
        if (value < 1000) return digits + 2;
        if (value < 10000) return digits + 3;
        value /= 10000u;
        digits += 4;
    }
}

/* Decimal digits of `value` written at `out` (at most 20 bytes, no
 * terminator); returns the number of bytes written. */
static inline int seen_sb_format_u64(char* out, uint64_t value) {
    int digits = seen_sb_u64_digits(value);
    char* write = out + digits;
    while (value >= 100) {
        unsigned pair = (unsigned)(value % 100);
        value /= 100;
        write -= 2;
        memcpy(write, seen_sb_digit_pairs + 2 * pair, 2);
    }
    if (value >= 10) {
        write -= 2;
        memcpy(write, seen_sb_digit_pairs + 2 * (unsigned)value, 2);
    } else {
        *--write = (char)('0' + (char)value);
    }
    return digits;
}

static inline int seen_sb_format_i64(char* out, int64_t value) {
    uint64_t magnitude = (uint64_t)value;
    int sign = 0;
    if (value < 0) {
        *out++ = '-';
        magnitude = 0 - magnitude;
        sign = 1;
    }
    return sign + seen_sb_format_u64(out, magnitude);
}

// Fast float-to-string with 6 decimal places (avoids snprintf overhead)
static inline int fast_f64_to_buf(char* buf, double f) {
    int pos = 0;
    if (f < 0) { buf[pos++] = '-'; f = -f; }
    // Handle integer part
    uint64_t int_part = (uint64_t)f;
    double frac = f - (double)int_part;
    // Write integer part
    pos += seen_sb_format_u64(buf + pos, int_part);
    // Write decimal point and 6 fractional digits
    buf[pos++] = '.';
    // Multiply by 1e6 and round
    uint64_t frac_digits = (uint64_t)(frac * 1000000.0 + 0.5);
    if (frac_digits >= 1000000) { frac_digits = 999999; }
    buf[pos + 5] = '0' + (char)(frac_digits % 10); frac_digits /= 10;
    buf[pos + 4] = '0' + (char)(frac_digits % 10); frac_digits /= 10;
    buf[pos + 3] = '0' + (char)(frac_digits % 10); frac_digits /= 10;
    buf[pos + 2] = '0' + (char)(frac_digits % 10); frac_digits /= 10;
    buf[pos + 1] = '0' + (char)(frac_digits % 10); frac_digits /= 10;
    buf[pos + 0] = '0' + (char)(frac_digits % 10);
    pos += 6;
    return pos;
}

// Append a float with 6 decimal places, formatted in place
int64_t StringBuilder_appendFloat(void* s, double f) {
    StringBuilder* sb = (StringBuilder*)s;
    SeenArray* buf = seen_sb_buffer(sb);
    /* sign + 20 integer digits + point + 6 fraction digits */
    char* out = seen_sb_tail(buf, 28);
    buf->len += fast_f64_to_buf(out, f);
    sb->totalLength = buf->len;
    return 0;
}

// Append a decimal integer, formatted in place
int64_t StringBuilder_appendInt(void* s, int64_t n) {
    StringBuilder* sb = (StringBuilder*)s;
    SeenArray* buf = seen_sb_buffer(sb);
    /* sign + 20 digits */
    char* out = seen_sb_tail(buf, 21);
    buf->len += seen_sb_format_i64(out, n);
    sb->totalLength = buf->len;
    return 0;
}

// Append one Unicode code point as UTF-8 (same encoding as seen_char_to_str)
int64_t StringBuilder_appendChar(void* s, int64_t c) {
    StringBuilder* sb = (StringBuilder*)s;
    SeenArray* buf = seen_sb_buffer(sb);
    char* out = seen_sb_tail(buf, 4);
    int len;
    if (c < 0x80) {
        out[0] = (char)c;
        len = 1;
    } else if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        len = 2;
    } else if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        len = 3;
    } else {
        out[0] = (char)(0xF0 | (c >> 18));
        out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[3] = (char)(0x80 | (c & 0x3F));
        len = 4;
    }
    buf->len += len;
    sb->totalLength = buf->len;
    return 0;
}

// ----------------------------------------------------------------------------
// Direct byte access (seen_std str.string StringBuilder methods). Each entry
// point takes the builder's `parts` buffer; the ones that change the length
// return the new length for the caller to store in totalLength.
// ----------------------------------------------------------------------------

/* Borrowed view of the bytes: no copy, NUL-terminated, valid until the
 * builder is next appended to, cleared, truncated or freed. */
SeenString seen_sb_view(SeenArray* bytes) {
    SeenArray* buf = seen_sb_bytes(bytes);
    SeenString result = { 0, "" };
    if (buf->len <= 0) return result;
    char* tail = seen_sb_tail(buf, 0);
    *tail = 0;
    return seen_str_make(seen_sb_data(buf), buf->len);
}

int64_t seen_sb_capacity(SeenArray* bytes) {
    SeenArray* buf = seen_sb_bytes(bytes);
    return buf->cap > SEEN_SB_PREFIX ? buf->cap - SEEN_SB_PREFIX - 1 : 0;
}

void seen_sb_reserve(SeenArray* bytes, int64_t additional) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (additional > 0) (void)seen_sb_tail(buf, additional);
}

static void seen_sb_index_abort(const char* what, int64_t index, int64_t len) {
    fprintf(stderr, "StringBuilder %s: index %lld out of bounds for length %lld\n",
        what, (long long)index, (long long)len);
    abort();
}

int64_t seen_sb_byte_at(SeenArray* bytes, int64_t index) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (__builtin_expect(index < 0 || index >= buf->len, 0)) {
        seen_sb_index_abort("byteAt", index, buf->len);
    }
    return (int64_t)((const uint8_t*)seen_sb_data(buf))[index];
}

void seen_sb_set_byte(SeenArray* bytes, int64_t index, int64_t value) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (__builtin_expect(index < 0 || index >= buf->len, 0)) {
        seen_sb_index_abort("setByteAt", index, buf->len);
    }
    ((uint8_t*)seen_sb_data(buf))[index] = (uint8_t)(value & 255);
}

int64_t seen_sb_append_byte(SeenArray* bytes, int64_t value) {
    SeenArray* buf = seen_sb_bytes(bytes);
    char* out = seen_sb_tail(buf, 1);
    *out = (char)(value & 255);
    buf->len += 1;
    return buf->len;
}

/* Append text[start, end) without materialising the substring. */
int64_t seen_sb_append_slice(SeenArray* bytes, SeenString text, int64_t start,
                             int64_t end) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (!seen_str_ptr(&text)) return buf->len;
    if (start < 0) start = 0;
    if (end > seen_str_len(text)) end = seen_str_len(text);
    if (end <= start) return buf->len;
    return seen_sb_append_bytes(buf, seen_str_ptr(&text) + start, end - start);
}

/* Shorten the contents to `length` bytes; the capacity is kept. */
int64_t seen_sb_truncate(SeenArray* bytes, int64_t length) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (length < 0) length = 0;
    if (length < buf->len) buf->len = length;
    return buf->len;
}

/* Give unused capacity back to the allocator. */
void seen_sb_shrink(SeenArray* bytes) {
    SeenArray* buf = seen_sb_bytes(bytes);
    int64_t wanted = SEEN_SB_PREFIX + buf->len + 1;
    if (wanted < SEEN_SB_PREFIX + SEEN_SB_MIN_CAPACITY)
        wanted = SEEN_SB_PREFIX + SEEN_SB_MIN_CAPACITY;
    if (!buf->data || buf->cap <= wanted) return;
    void* data = seen_array_buffer_try_realloc(buf, buf->cap, wanted);
    if (!data) return;
    buf->data = data;
    buf->cap = wanted;
}

/* Substring search over a buffer that can be megabytes long (the compiler
 * scans its output for declarations): use the C library's memmem where there
 * is one. Same results as seen_string_index_of_bytes. */
static int64_t seen_sb_find(SeenString text, SeenString needle, int64_t start) {
#if !defined(_WIN32)
    if (start < 0) start = 0;
    if (seen_str_len(needle) > 1 && seen_str_ptr(&text) && seen_str_ptr(&needle) && seen_str_len(text) >= seen_str_len(needle) &&
        start <= seen_str_len(text) - seen_str_len(needle)) {
        const char* found = (const char*)memmem(seen_str_ptr(&text) + start,
            (size_t)(seen_str_len(text) - start), seen_str_ptr(&needle), (size_t)seen_str_len(needle));
        return found ? (int64_t)(found - seen_str_ptr(&text)) : -1;
    }
#endif
    return seen_string_index_of_bytes(text, needle, start);
}

bool seen_sb_contains(SeenArray* bytes, SeenString needle) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (!buf->data) return seen_str_len(needle) == 0;
    SeenString text = { buf->len, seen_sb_data(buf) };
    return seen_sb_find(text, needle, 0) >= 0;
}

int64_t seen_sb_index_of(SeenArray* bytes, SeenString needle, int64_t start) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (!buf->data) return seen_str_len(needle) == 0 && start <= 0 ? 0 : -1;
    SeenString text = { buf->len, seen_sb_data(buf) };
    return seen_sb_find(text, needle, start);
}

/* True when some line of the contents holds `needle` together with one of
 * the newline-separated `alternatives`. (One string for the alternatives keeps
 * the call within the argument registers, where a by-value string cannot be
 * split between a register and the stack.) */
bool seen_sb_line_contains(SeenArray* bytes, SeenString needle,
                           SeenString alternatives) {
    SeenArray* buf = seen_sb_bytes(bytes);
    if (seen_str_len(needle) <= 0 || seen_str_len(alternatives) <= 0 || !seen_str_ptr(&alternatives)) {
        return false;
    }
    if (!buf->data) return false;
    const char* data = seen_sb_data(buf);
    int64_t len = buf->len;
    SeenString text = { len, seen_sb_data(buf) };
    int64_t from = 0;
    while (from < len) {
        int64_t hit = seen_sb_find(text, needle, from);
        if (hit < 0) return false;
        int64_t line_start = hit;
        while (line_start > 0 && data[line_start - 1] != '\n') line_start--;
        const char* newline = (const char*)memchr(data + hit, '\n',
            (size_t)(len - hit));
        int64_t line_end = newline ? (int64_t)(newline - data) : len;
        SeenString line = { line_end - line_start, (char*)data + line_start };
        int64_t option_start = 0;
        while (option_start <= seen_str_len(alternatives)) {
            const char* option_end = (const char*)memchr(
                seen_str_ptr(&alternatives) + option_start, '\n',
                (size_t)(seen_str_len(alternatives) - option_start));
            int64_t option_len = option_end
                ? (int64_t)(option_end - seen_str_ptr(&alternatives)) - option_start
                : seen_str_len(alternatives) - option_start;
            SeenString option = { option_len, seen_str_ptr(&alternatives) + option_start };
            if (option_len > 0 && seen_sb_find(line, option, 0) >= 0) return true;
            option_start += option_len + 1;
        }
        from = line_end + 1;
    }
    return false;
}

// ============================================================================
// Map (Hash Map) Implementation
// String-key compatibility map with insertion-ordered entries and indexed lookup.
// ============================================================================

#define MAP_INITIAL_CAPACITY 32
#define MAP_INITIAL_INDEX_CAPACITY 64

typedef struct {
    uint64_t magic;
    SeenString* keys;
    int64_t* values;
    int64_t* index_entries;
    uint8_t* index_states;
    int64_t size;
    int64_t capacity;
    int64_t index_capacity;
} SeenMap;

static int64_t Map_checked_bytes(int64_t count, int64_t elem_size, const char* context) {
    if (count < 0 || elem_size < 0 || (elem_size != 0 && count > INT64_MAX / elem_size)) {
        seen_oom_abort(context, INT64_MAX);
    }
    return count * elem_size;
}

static void* Map_alloc_array(SeenMap* map, int64_t count, int64_t elem_size,
    const char* context) {
    int64_t bytes = Map_checked_bytes(count, elem_size, context);
    void* ptr = seen_container_try_alloc(map, bytes > 0 ? bytes : 1);
    if (!ptr) seen_oom_abort(context, bytes);
    return ptr;
}

static void* Map_calloc_array(SeenMap* map, int64_t count, int64_t elem_size,
    const char* context) {
    void* ptr = seen_container_try_calloc(map, count > 0 ? count : 1,
        elem_size > 0 ? elem_size : 1);
    if (!ptr) seen_oom_abort(context, Map_checked_bytes(count, elem_size, context));
    return ptr;
}

static int64_t Map_next_power_of_two(int64_t needed, const char* context) {
    int64_t capacity = MAP_INITIAL_INDEX_CAPACITY;
    while (capacity < needed) {
        if (capacity > INT64_MAX / 2) seen_oom_abort(context, INT64_MAX);
        capacity *= 2;
    }
    return capacity;
}

static int64_t Map_next_entry_capacity(int64_t capacity, const char* context) {
    if (capacity > INT64_MAX / 2) seen_oom_abort(context, INT64_MAX);
    return capacity * 2;
}

// 64-bit FNV-1a over bytes: the one string/key hash shared by Map, the
// HashMap string variant and seen_hash_int.
static inline uint64_t seen_fnv1a_bytes(const void* bytes, int64_t len) {
    const uint8_t* data = (const uint8_t*)bytes;
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (int64_t i = 0; i < len; i++) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

static inline bool seen_string_bytes_equal(SeenString a, SeenString b) {
    return seen_str_len(a) == seen_str_len(b) && (seen_str_len(a) == 0 || memcmp(seen_str_ptr(&a), seen_str_ptr(&b), seen_str_len(a)) == 0);
}

static uint64_t Map_hash_key(SeenString key) {
    return seen_fnv1a_bytes(seen_str_ptr(&key), seen_str_len(key));
}

static void Map_check(SeenMap* map, const char* fn) {
    if (!map || map->magic != 0x5345454E4D4150ULL) {
        fprintf(stderr, "%s: invalid map pointer\n", fn);
        abort();
    }
    if (map->capacity <= 0 || map->index_capacity <= 0 || map->size < 0 ||
        map->size > map->capacity || !map->keys || !map->values ||
        !map->index_entries || !map->index_states ||
        (map->index_capacity & (map->index_capacity - 1)) != 0) {
        fprintf(stderr, "%s: corrupt map state (size=%ld cap=%ld index_cap=%ld)\n",
            fn, (long)map->size, (long)map->capacity, (long)map->index_capacity);
        abort();
    }
}

static int64_t Map_index_find(SeenMap* map, SeenString key, bool* found) {
    uint64_t hash = Map_hash_key(key);
    int64_t mask = map->index_capacity - 1;
    int64_t idx = (int64_t)(hash & (uint64_t)mask);
    for (int64_t probe = 0; probe < map->index_capacity; probe++) {
        if (map->index_states[idx] == 0) {
            *found = false;
            return idx;
        }
        int64_t entry = map->index_entries[idx];
        if (entry >= 0 && entry < map->size && seen_string_bytes_equal(map->keys[entry], key)) {
            *found = true;
            return idx;
        }
        idx = (idx + 1) & mask;
    }

    fprintf(stderr, "Map_index_find: full index without empty slot\n");
    abort();
}

static void Map_index_insert_existing(SeenMap* map, int64_t entry) {
    bool found = false;
    int64_t slot = Map_index_find(map, map->keys[entry], &found);
    map->index_entries[slot] = entry;
    map->index_states[slot] = 1;
}

static void Map_rebuild_index(SeenMap* map, int64_t requested_capacity) {
    int64_t old_capacity = map->index_capacity;
    int64_t* old_entries = map->index_entries;
    uint8_t* old_states = map->index_states;
    int64_t new_capacity = Map_next_power_of_two(requested_capacity, "Map_rebuild_index capacity");

    map->index_capacity = new_capacity;
    map->index_entries = (int64_t*)Map_alloc_array(map,
        new_capacity, (int64_t)sizeof(int64_t), "Map_rebuild_index entries");
    map->index_states = (uint8_t*)Map_calloc_array(map,
        new_capacity, (int64_t)sizeof(uint8_t), "Map_rebuild_index states");

    for (int64_t i = 0; i < map->size; i++) {
        Map_index_insert_existing(map, i);
    }

    // Region-aware: storage of a region map stays until the region ends.
    seen_runtime_free_budgeted(old_entries, Map_checked_bytes(
        old_capacity, (int64_t)sizeof(int64_t), "Map_rebuild_index old entries"));
    seen_runtime_free_budgeted(old_states, Map_checked_bytes(
        old_capacity, (int64_t)sizeof(uint8_t), "Map_rebuild_index old states"));
}

SEEN_WEAK void* Map_new(void) {
    SeenMap* map = (SeenMap*)seen_container_try_alloc(NULL, sizeof(SeenMap));
    if (!map) seen_oom_abort("Map_new header", sizeof(SeenMap));
    map->magic = 0x5345454E4D4150ULL;
    map->capacity = MAP_INITIAL_CAPACITY;
    map->index_capacity = MAP_INITIAL_INDEX_CAPACITY;
    map->size = 0;
    map->keys = (SeenString*)Map_alloc_array(map,
        map->capacity, (int64_t)sizeof(SeenString), "Map_new keys");
    map->values = (int64_t*)Map_alloc_array(map,
        map->capacity, (int64_t)sizeof(int64_t), "Map_new values");
    map->index_entries = (int64_t*)Map_alloc_array(map,
        map->index_capacity, (int64_t)sizeof(int64_t), "Map_new index entries");
    map->index_states = (uint8_t*)Map_calloc_array(map,
        map->index_capacity, (int64_t)sizeof(uint8_t), "Map_new index states");
    return map;
}

static void Map_grow_entries(SeenMap* map) {
    Map_check(map, "Map_grow_entries");
    int64_t old_capacity = map->capacity;
    int64_t new_capacity = Map_next_entry_capacity(map->capacity, "Map_grow_entries capacity");
    int64_t old_key_bytes = Map_checked_bytes(
        old_capacity, (int64_t)sizeof(SeenString), "Map_grow_entries old keys");
    int64_t new_key_bytes = Map_checked_bytes(
        new_capacity, (int64_t)sizeof(SeenString), "Map_grow_entries new keys");
    int64_t old_value_bytes = Map_checked_bytes(
        old_capacity, (int64_t)sizeof(int64_t), "Map_grow_entries old values");
    int64_t new_value_bytes = Map_checked_bytes(
        new_capacity, (int64_t)sizeof(int64_t), "Map_grow_entries new values");

    SeenString* new_keys = (SeenString*)seen_try_realloc(
        map->keys, old_key_bytes, new_key_bytes);
    if (!new_keys) seen_oom_abort("Map_grow_entries keys", new_key_bytes);
    int64_t* new_values = (int64_t*)seen_try_realloc(
        map->values, old_value_bytes, new_value_bytes);
    if (!new_values) seen_oom_abort("Map_grow_entries values", new_value_bytes);

    map->keys = new_keys;
    map->values = new_values;
    map->capacity = new_capacity;
}

SEEN_WEAK int64_t Map_put(void* m, SeenString key, int64_t value) {
    SeenMap* map = (SeenMap*)m;
    Map_check(map, "Map_put");

    bool found = false;
    int64_t slot = Map_index_find(map, key, &found);
    if (found) {
        int64_t entry = map->index_entries[slot];
        int64_t old_value = map->values[entry];
        map->values[entry] = value;
        return old_value;
    }

    if (map->size >= map->capacity) {
        Map_grow_entries(map);
    }

    if ((map->size + 1) * 10 >= map->index_capacity * 7) {
        Map_rebuild_index(map, map->index_capacity * 2);
        slot = Map_index_find(map, key, &found);
    }

    if (seen_str_len(key) < 0 || seen_str_len(key) == INT64_MAX) {
        seen_oom_abort("Map_put key", INT64_MAX);
    }
    int64_t key_bytes = Map_checked_bytes(seen_str_len(key) + 1, 1, "Map_put key");
    char* key_copy = (char*)seen_container_try_alloc(map, key_bytes);
    if (!key_copy) seen_oom_abort("Map_put key", key_bytes);
    if (seen_str_len(key) > 0) {
        memcpy(key_copy, seen_str_ptr(&key), seen_str_len(key));
    }
    key_copy[seen_str_len(key)] = 0;

    map->keys[map->size] = seen_str_make(key_copy, seen_str_len(key));
    map->values[map->size] = value;
    map->index_entries[slot] = map->size;
    map->index_states[slot] = 1;
    map->size++;

    return 0;  // No previous value
}

/* Destroy a Map: its key copies, storage and header. A no-op for a map that
 * lives in a routed region (the region releases it). */
SEEN_WEAK void Map_free(void* m) {
    SeenMap* map = (SeenMap*)m;
    if (!map || seen_container_in_region(map)) return;
    Map_check(map, "Map_free");
    for (int64_t i = 0; i < map->size; i++) {
        seen_runtime_free_budgeted(seen_str_ptr(&map->keys[i]), seen_str_len(map->keys[i]) + 1);
    }
    seen_runtime_free_budgeted(map->keys, map->capacity * (int64_t)sizeof(SeenString));
    seen_runtime_free_budgeted(map->values, map->capacity * (int64_t)sizeof(int64_t));
    seen_runtime_free_budgeted(map->index_entries,
        map->index_capacity * (int64_t)sizeof(int64_t));
    seen_runtime_free_budgeted(map->index_states, map->index_capacity);
    map->magic = 0;
    seen_runtime_free_budgeted(map, (int64_t)sizeof(SeenMap));
}

SEEN_WEAK int64_t Map_set(void* m, SeenString key, int64_t value) {
    return Map_put(m, key, value);
}

SEEN_WEAK int64_t Map_get(void* m, SeenString key) {
    SeenMap* map = (SeenMap*)m;
    Map_check(map, "Map_get");

    bool found = false;
    int64_t slot = Map_index_find(map, key, &found);
    if (found) {
        return map->values[map->index_entries[slot]];
    }

    return 0;  // Not found, return 0 (or could use sentinel)
}

SEEN_WEAK int64_t Map_size(void* m) {
    SeenMap* map = (SeenMap*)m;
    Map_check(map, "Map_size");
    return map->size;
}

SEEN_WEAK bool Map_containsKey(void* m, SeenString key) {
    SeenMap* map = (SeenMap*)m;
    Map_check(map, "Map_containsKey");

    bool found = false;
    Map_index_find(map, key, &found);
    return found;
}

SEEN_WEAK bool Map_containsValue(void* m, int64_t value) {
    SeenMap* map = (SeenMap*)m;
    Map_check(map, "Map_containsValue");

    for (int64_t i = 0; i < map->size; i++) {
        if (map->values[i] == value) {
            return true;
        }
    }

    return false;
}

SEEN_WEAK SeenArray Map_keys(void* m) {
    SeenMap* map = (SeenMap*)m;
    Map_check(map, "Map_keys");

    SeenArray result;
    result.len = map->size;
    result.cap = map->size;
    result.element_size = sizeof(SeenString);
    int64_t data_bytes = Map_checked_bytes(
        map->size, (int64_t)sizeof(SeenString), "Map_keys result");
    result.data = seen_value_try_malloc(data_bytes > 0 ? data_bytes : 1);
    if (!result.data) seen_oom_abort("Map_keys result", data_bytes);

    for (int64_t i = 0; i < map->size; i++) {
        ((SeenString*)result.data)[i] = map->keys[i];
    }

    return result;
}

SEEN_WEAK SeenArray Map_values(void* m) {
    SeenMap* map = (SeenMap*)m;
    Map_check(map, "Map_values");

    SeenArray result;
    result.len = map->size;
    result.cap = map->size;
    result.element_size = sizeof(int64_t);
    int64_t data_bytes = Map_checked_bytes(
        map->size, (int64_t)sizeof(int64_t), "Map_values result");
    result.data = seen_value_try_malloc(data_bytes > 0 ? data_bytes : 1);
    if (!result.data) seen_oom_abort("Map_values result", data_bytes);

    for (int64_t i = 0; i < map->size; i++) {
        ((int64_t*)result.data)[i] = map->values[i];
    }

    return result;
}

// ============================================================================
// Bootstrap Stub Functions
// These are placeholders for functionality not yet fully compiled
// The actual implementations are now compiled from Seen source code
// ============================================================================

// C Generator stubs (unused for LLVM backend but kept for future)
void* CGenerator_new(void) {
    printf("ERROR: CGenerator_new stub called - C backend not implemented\n");
    return NULL;
}

SeenString CGenerator_generate(void* gen, void* program) {
    printf("ERROR: CGenerator_generate stub called - C backend not implemented\n");
    SeenString empty = { 0, "" };
    return empty;
}

// ============================================================================
// Result/Option Type Stubs
// ============================================================================


// Generic default value - returns null/zero for any type
// Used by Option<T> for default initialization
void* __default(void) { return NULL; }

// SeenTokenType is actually i64 (enum), unwrap just returns the value
int64_t SeenTokenType_unwrap(int64_t value) { return value; }

// ============================================================================
// LSP Type Unwrap Functions
// For nullable class types (T?), unwrap returns the pointer-as-int64
// ============================================================================

int64_t LspPosition_unwrap(void* ptr) {
    if (!ptr) {
        fprintf(stderr, "LspPosition_unwrap: called on null\n");
        abort();
    }
    return (int64_t)ptr;
}

int64_t Position_unwrap(void* ptr) {
    if (!ptr) {
        fprintf(stderr, "Position_unwrap: called on null\n");
        abort();
    }
    return (int64_t)ptr;
}

int64_t Range_unwrap(void* ptr) {
    if (!ptr) {
        fprintf(stderr, "Range_unwrap: called on null\n");
        abort();
    }
    return (int64_t)ptr;
}

int64_t TextDocumentIdentifier_unwrap(void* ptr) {
    return (int64_t)ptr;
}

int64_t TextDocumentItem_unwrap(void* ptr) {
    return (int64_t)ptr;
}

int64_t TextDocumentContentChangeEvent_unwrap(void* ptr) {
    return (int64_t)ptr;
}

int64_t VersionedTextDocumentIdentifier_unwrap(void* ptr) {
    return (int64_t)ptr;
}

void* Document_unwrap(void* ptr) {
    if (!ptr) {
        fprintf(stderr, "Document_unwrap: called on null\n");
        abort();
    }
    return ptr;
}

void* Hover_unwrap(void* ptr) {
    return ptr;
}

void* MarkupContent_unwrap(void* ptr) {
    return ptr;
}

void* TextEdit_unwrap(void* ptr) {
    return ptr;
}

void* CodeAction_unwrap(void* ptr) {
    return ptr;
}

void* CompletionItem_unwrap(void* ptr) {
    return ptr;
}

void* CompletionList_unwrap(void* ptr) {
    return ptr;
}

void* DidOpenTextDocumentParams_unwrap(void* ptr) {
    return ptr;
}

void* DidChangeTextDocumentParams_unwrap(void* ptr) {
    return ptr;
}

void* DidCloseTextDocumentParams_unwrap(void* ptr) {
    return ptr;
}

void* CompletionParams_unwrap(void* ptr) {
    return ptr;
}

void* TextDocumentPositionParams_unwrap(void* ptr) {
    return ptr;
}

void* HoverParams_unwrap(void* ptr) {
    return ptr;
}

void* DefinitionParams_unwrap(void* ptr) {
    return ptr;
}

void* CodeActionParams_unwrap(void* ptr) {
    return ptr;
}

void* DocumentFormattingParams_unwrap(void* ptr) {
    return ptr;
}

void* SeenDocument_unwrap(void* ptr) {
    return ptr;
}

void* Location_unwrap(void* ptr) {
    return ptr;
}

void* Diagnostic_unwrap(void* ptr) {
    return ptr;
}

void* InitializeParams_unwrap(void* ptr) {
    return ptr;
}

void* LspError_unwrap(void* ptr) {
    return ptr;
}

void* LspMessage_unwrap(void* ptr) {
    return ptr;
}

int64_t JsonValue_unwrap(void* ptr) {
    return (int64_t)ptr;
}

// ============================================================================
// Typechecker Type Stubs
// ============================================================================

void* TypeError(void) { return seen_try_calloc(1, 64); }
void* FunctionType(void) { return seen_try_calloc(1, 64); }
void* ClassType(void) { return seen_try_calloc(1, 64); }
void* InterfaceType(void) { return seen_try_calloc(1, 64); }
void* Location(void) { return seen_try_calloc(1, 32); }

// TypeError methods are now defined in compiler_seen/src/typechecker/interfaces.seen
// as a proper Seen class with full implementations; stubs removed to avoid duplicate symbols.

// ============================================================================
// Parser Node Constructor Stubs
// These have weak linkage so user-defined versions can override them
// ============================================================================

SEEN_WEAK void* TypeNode_new(void) {
    // Simple struct with name field
    void* node = seen_try_calloc(1, 64);
    return node;
}

SEEN_WEAK void* ItemNode_new(void) {
    void* node = seen_try_calloc(1, 256);
    return node;
}

SEEN_WEAK void* ParamNode_new(void) {
    void* node = seen_try_calloc(1, 128);
    return node;
}

SEEN_WEAK void* ImportSymbolNode_new(void) {
    void* node = seen_try_calloc(1, 64);
    return node;
}

// ============================================================================
// String/StringBuilder Stubs
// ============================================================================

int64_t seen_text_indexOf(SeenString text, SeenString needle, int64_t start) {
    return seen_string_index_of_fast(text, needle, start);
}

int64_t seen_text_lastIndexOf(SeenString text, SeenString needle, int64_t start) {
    if (seen_str_len(needle) == 0) {
        if (start < 0 || start > seen_str_len(text)) return seen_str_len(text);
        return start;
    }
    if (start < 0 || start >= seen_str_len(text)) {
        return seen_string_last_index_of_fast(text, needle);
    }
    if (!seen_str_ptr(&text) || !seen_str_ptr(&needle) || seen_str_len(text) < 0 || seen_str_len(needle) < 0) return -1;
    if (seen_str_len(needle) > seen_str_len(text)) return -1;
    int64_t max_start = seen_str_len(text) - seen_str_len(needle);
    if (start > max_start) start = max_start;
    while (start >= 0) {
        if (seen_str_ptr(&text)[start] == seen_str_ptr(&needle)[0] &&
            (seen_str_len(needle) == 1 ||
             memcmp(seen_str_ptr(&text) + start + 1, seen_str_ptr(&needle) + 1,
                    (size_t)(seen_str_len(needle) - 1)) == 0)) {
            return start;
        }
        start--;
    }
    return -1;
}

int64_t indexOf(SeenString text, SeenString needle, int64_t start) {
    return seen_text_indexOf(text, needle, start);
}

int64_t lastIndexOf(SeenString text, SeenString needle, int64_t start) {
    return seen_text_lastIndexOf(text, needle, start);
}

// ============================================================================
// Stdin/Stdout Functions (for LSP and interactive programs)
// ============================================================================

// Read a single line from stdin (blocking)
// Returns the line including newline character if present
SeenString __ReadStdinLine(void) {
#ifdef _WIN32
    // getline is not available on Windows/mingw; use fgets with dynamic buffer
    size_t capacity = 256;
    char* buffer = (char*)seen_try_malloc((int64_t)capacity);
    if (!buffer) { SeenString empty = { 0, "" }; return empty; }
    size_t len = 0;
    while (1) {
        if (!fgets(buffer + len, (int)(capacity - len), stdin)) {
            if (len == 0) {
                seen_runtime_free_budgeted(buffer, (int64_t)capacity);
                SeenString empty = { 0, "" };
                return empty;
            }
            break;
        }
        len = strlen(buffer);
        if (len > 0 && buffer[len - 1] == '\n') break;
        if (len + 1 >= capacity) {
            size_t old_capacity = capacity;
            capacity *= 2;
            char* grown = (char*)seen_try_realloc(buffer, (int64_t)old_capacity,
                (int64_t)capacity);
            if (!grown) {
                seen_runtime_free_budgeted(buffer, (int64_t)old_capacity);
                SeenString empty = { 0, "" };
                return empty;
            }
            buffer = grown;
        }
    }
    SeenString result = seen_runtime_copy_string_slice(buffer, (int64_t)len,
        "__ReadStdinLine");
    seen_runtime_free_budgeted(buffer, (int64_t)capacity);
    return result;
#else
    char* buffer = NULL;
    size_t capacity = 0;
    ssize_t len = getline(&buffer, &capacity, stdin);

    if (len < 0) {
        // EOF or error
        free(buffer);
        SeenString empty = { 0, "" };
        return empty;
    }

    // getline includes the newline, keep it
    SeenString result = seen_runtime_copy_string_slice(buffer, (int64_t)len,
        "__ReadStdinLine");
    free(buffer);
    return result;
#endif
}

// Read exactly N bytes from stdin (blocking)
// Returns exactly count bytes, or fewer if EOF is reached
SeenString __ReadStdinBytes(int64_t count) {
    if (count <= 0) {
        SeenString empty = { 0, "" };
        return empty;
    }

    char* buffer = seen_string_alloc_chars(count, "__ReadStdinBytes");

    size_t total_read = 0;
    while (total_read < (size_t)count) {
        size_t read = fread(buffer + total_read, 1, count - total_read, stdin);
        if (read == 0) {
            // EOF or error
            break;
        }
        total_read += read;
    }

    buffer[total_read] = '\0';
    return seen_string_owned_result(buffer, count, (int64_t)total_read,
        "__ReadStdinBytes");
}

// Flush stdout buffer
void __FlushStdout(void) {
    fflush(stdout);
}

// Print string to stdout without newline (for LSP Content-Length headers)
void __PrintRaw(SeenString s) {
    fwrite(seen_str_ptr(&s), 1, seen_str_len(s), stdout);
}

// ============================================================================
// Benchmark Intrinsics
// ============================================================================

void __Print(SeenString s) {
    fwrite(seen_str_ptr(&s), 1, seen_str_len(s), stdout);
}

void __PrintInt(int64_t n) {
    printf("%lld", (long long)n);
}

void __PrintFloat(double f) {
    printf("%.9f", f);
}

double __IntToFloat(int64_t i) {
    return (double)i;
}

int64_t __FloatToInt(double f) {
    return (int64_t)f;
}

double __GetTime(void) {
#ifdef _WIN32
    LARGE_INTEGER freq, count;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);
    return (double)count.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

double __Sqrt(double x) {
    return sqrt(x);
}

double __Sin(double x) { return sin(x); }
double __Cos(double x) { return cos(x); }
double __Exp(double x) { return exp(x); }
double __Log(double x) { return log(x); }
double __Fabs(double x) { return fabs(x); }
double __Pow(double x, double y) { return pow(x, y); }
double __Asin(double x) { return asin(x); }
double __Acos(double x) { return acos(x); }
double __Atan(double x) { return atan(x); }
double __Atan2(double y, double x) { return atan2(y, x); }
double __Sinh(double x) { return sinh(x); }
double __Cosh(double x) { return cosh(x); }
double __Tanh(double x) { return tanh(x); }
double __Tan(double x) { return tan(x); }
double __Log10(double x) { return log10(x); }

SeenString __FloatToString(double f) {
    char buf[64];
    int len = snprintf(buf, sizeof(buf), "%.6f", f);
    /* An owned String: headered in rc mode, like every other producer. */
    SeenStringShort small = { { 0 } };
    char* data = seen_string_open_pool(&small, len, "__FloatToString");
    memcpy(data, buf, len + 1);
    return seen_string_close(&small, data, len);
}

// ============================================================================
// Profiling Runtime Functions (for @profile decorator)
// ============================================================================

// Maximum number of unique profiled functions
#define SEEN_MAX_PROFILE_ENTRIES 1024

// Global profiling state
static SeenProfileEntry g_profile_entries[SEEN_MAX_PROFILE_ENTRIES];
static int g_profile_count = 0;
static int g_profile_initialized = 0;

// Call stack for tracking nested calls (to calculate self time)
#define SEEN_MAX_PROFILE_DEPTH 256
static int g_profile_stack_indices[SEEN_MAX_PROFILE_DEPTH];
static uint64_t g_profile_stack_starts[SEEN_MAX_PROFILE_DEPTH];
static int g_profile_stack_depth = 0;

// Get current time in nanoseconds
static uint64_t __seen_profile_now_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER freq, count;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);
    return (uint64_t)((double)count.QuadPart / (double)freq.QuadPart * 1e9);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

// Find or create profile entry for a function
static int __seen_profile_find_or_create(const char* func_name) {
    // Linear search (could be optimized with hash table for many functions)
    for (int i = 0; i < g_profile_count; i++) {
        if (strcmp(g_profile_entries[i].name, func_name) == 0) {
            return i;
        }
    }
    // Create new entry
    if (g_profile_count < SEEN_MAX_PROFILE_ENTRIES) {
        int idx = g_profile_count++;
        g_profile_entries[idx].name = func_name;
        g_profile_entries[idx].call_count = 0;
        g_profile_entries[idx].total_ns = 0;
        g_profile_entries[idx].self_ns = 0;
        g_profile_entries[idx].start_ns = 0;
        g_profile_entries[idx].depth = 0;
        return idx;
    }
    return -1;  // Table full
}

// Compare function for qsort (sort by total time descending)
static int __seen_profile_compare(const void* a, const void* b) {
    const SeenProfileEntry* ea = (const SeenProfileEntry*)a;
    const SeenProfileEntry* eb = (const SeenProfileEntry*)b;
    if (eb->total_ns > ea->total_ns) return 1;
    if (eb->total_ns < ea->total_ns) return -1;
    return 0;
}

void __seen_profile_init(void) {
    if (!g_profile_initialized) {
        g_profile_initialized = 1;
        atexit(__seen_profile_report);
    }
}

void __seen_profile_enter(const char* func_name) {
    __seen_profile_init();

    int idx = __seen_profile_find_or_create(func_name);
    if (idx < 0) return;

    uint64_t now = __seen_profile_now_ns();

    SeenProfileEntry* entry = &g_profile_entries[idx];
    entry->call_count++;
    entry->depth++;

    if (entry->depth == 1) {
        // First entry (not recursive)
        entry->start_ns = now;
    }

    // Push to call stack
    if (g_profile_stack_depth < SEEN_MAX_PROFILE_DEPTH) {
        g_profile_stack_indices[g_profile_stack_depth] = idx;
        g_profile_stack_starts[g_profile_stack_depth] = now;
        g_profile_stack_depth++;
    }
}

void __seen_profile_exit(const char* func_name) {
    uint64_t now = __seen_profile_now_ns();

    int idx = __seen_profile_find_or_create(func_name);
    if (idx < 0) return;

    SeenProfileEntry* entry = &g_profile_entries[idx];
    entry->depth--;

    if (entry->depth == 0 && entry->start_ns > 0) {
        // Calculate time for this call
        uint64_t duration = now - entry->start_ns;
        entry->total_ns += duration;
        entry->start_ns = 0;
    }

    // Pop from call stack and calculate self time
    if (g_profile_stack_depth > 0) {
        g_profile_stack_depth--;
        uint64_t call_duration = now - g_profile_stack_starts[g_profile_stack_depth];
        entry->self_ns += call_duration;

        // Subtract from parent's self time if there is a parent
        if (g_profile_stack_depth > 0) {
            int parent_idx = g_profile_stack_indices[g_profile_stack_depth - 1];
            if (parent_idx >= 0 && parent_idx < g_profile_count) {
                // Don't subtract now - will be handled when parent exits
            }
        }
    }
}

void __seen_profile_report(void) {
    if (g_profile_count == 0) return;

    fprintf(stderr, "\n");
    fprintf(stderr, "╔════════════════════════════════════════════════════════════════════════════╗\n");
    fprintf(stderr, "║                         SEEN PROFILING REPORT                              ║\n");
    fprintf(stderr, "╠════════════════════════════════════════════════════════════════════════════╣\n");

    // Sort by total time
    qsort(g_profile_entries, g_profile_count, sizeof(SeenProfileEntry), __seen_profile_compare);

    // Calculate total program time
    uint64_t total_program_ns = 0;
    for (int i = 0; i < g_profile_count; i++) {
        total_program_ns += g_profile_entries[i].self_ns;
    }

    fprintf(stderr, "║ %-40s %8s %10s %10s ║\n", "Function", "Calls", "Total(ms)", "Self(ms)");
    fprintf(stderr, "╠════════════════════════════════════════════════════════════════════════════╣\n");

    for (int i = 0; i < g_profile_count && i < 20; i++) {  // Top 20
        SeenProfileEntry* e = &g_profile_entries[i];
        double total_ms = (double)e->total_ns / 1000000.0;
        double self_ms = (double)e->self_ns / 1000000.0;

        // Truncate function name if too long
        char name_buf[41];
        strncpy(name_buf, e->name, 40);
        name_buf[40] = '\0';

        fprintf(stderr, "║ %-40s %8lu %10.2f %10.2f ║\n",
                name_buf, (unsigned long)e->call_count, total_ms, self_ms);
    }

    if (g_profile_count > 20) {
        fprintf(stderr, "║ ... and %d more functions                                                  ║\n",
                g_profile_count - 20);
    }

    fprintf(stderr, "╠════════════════════════════════════════════════════════════════════════════╣\n");
    fprintf(stderr, "║ Total profiled functions: %-4d                                             ║\n", g_profile_count);
    fprintf(stderr, "╚════════════════════════════════════════════════════════════════════════════╝\n");
}

// ============================================================================
// Component Framework Runtime (for @component decorator)
// ============================================================================

#define SEEN_MAX_COMPONENTS 4096
#define SEEN_MAX_CHILDREN 256

// Component state enum (matches ComponentState in seen_std)
typedef enum {
    SEEN_COMPONENT_UNINITIALIZED = 0,
    SEEN_COMPONENT_INITIALIZED = 1,
    SEEN_COMPONENT_MOUNTED = 2,
    SEEN_COMPONENT_UNMOUNTED = 3,
    SEEN_COMPONENT_DESTROYED = 4
} SeenComponentState;

// Component info stored in registry
typedef struct {
    int64_t id;
    char name[128];
    SeenComponentState state;
    int64_t parent_id;
    int64_t children[SEEN_MAX_CHILDREN];
    int child_count;
    int is_deterministic;
} SeenComponentInfo;

// Global component registry
static SeenComponentInfo g_components[SEEN_MAX_COMPONENTS];
static int g_component_count = 0;
static int64_t g_next_component_id = 1;
static int g_component_initialized = 0;

static void __seen_component_init(void) {
    if (g_component_initialized) return;
    g_component_initialized = 1;
    g_component_count = 0;
    g_next_component_id = 1;
    memset(g_components, 0, sizeof(g_components));
}

// Find component by ID
static SeenComponentInfo* __seen_component_find(int64_t id) {
    for (int i = 0; i < g_component_count; i++) {
        if (g_components[i].id == id) {
            return &g_components[i];
        }
    }
    return NULL;
}

// Register a new component and return its ID
int64_t __seen_component_register(SeenString name, int64_t parent_id) {
    __seen_component_init();

    if (g_component_count >= SEEN_MAX_COMPONENTS) {
        fprintf(stderr, "ERROR: Component registry full (max %d)\n", SEEN_MAX_COMPONENTS);
        return -1;
    }

    int64_t id = g_next_component_id++;
    SeenComponentInfo* info = &g_components[g_component_count++];

    info->id = id;
    // Copy name from SeenString
    if (seen_str_ptr(&name) && seen_str_len(name) > 0) {
        int copy_len = (seen_str_len(name) < 127) ? seen_str_len(name) : 127;
        memcpy(info->name, seen_str_ptr(&name), copy_len);
        info->name[copy_len] = '\0';
    } else {
        strcpy(info->name, "unknown");
    }
    info->state = SEEN_COMPONENT_INITIALIZED;
    info->parent_id = parent_id;
    info->child_count = 0;
    info->is_deterministic = 1;

    // Add to parent's children list
    if (parent_id > 0) {
        SeenComponentInfo* parent = __seen_component_find(parent_id);
        if (parent && parent->child_count < SEEN_MAX_CHILDREN) {
            parent->children[parent->child_count++] = id;
        }
    }

    return id;
}

// Unregister a component
void __seen_component_unregister(int64_t id) {
    SeenComponentInfo* info = __seen_component_find(id);
    if (!info) return;

    // Remove from parent's children list
    if (info->parent_id > 0) {
        SeenComponentInfo* parent = __seen_component_find(info->parent_id);
        if (parent) {
            for (int i = 0; i < parent->child_count; i++) {
                if (parent->children[i] == id) {
                    // Shift remaining children down
                    for (int j = i; j < parent->child_count - 1; j++) {
                        parent->children[j] = parent->children[j + 1];
                    }
                    parent->child_count--;
                    break;
                }
            }
        }
    }

    // Mark as destroyed (don't actually remove to avoid array compaction issues)
    info->state = SEEN_COMPONENT_DESTROYED;
    info->id = 0;  // Mark slot as reusable
}

// Set component state
void __seen_component_set_state(int64_t id, int64_t state) {
    SeenComponentInfo* info = __seen_component_find(id);
    if (info) {
        info->state = (SeenComponentState)state;
    }
}

// Get children of a component - returns Array<Int>
SeenArray* __seen_component_get_children(int64_t id) {
    SeenArray* arr = seen_arr_new_ptr_ptr();
    if (!arr) return NULL;

    SeenComponentInfo* info = __seen_component_find(id);
    if (info) {
        for (int i = 0; i < info->child_count; i++) {
            seen_arr_push_i64(arr, info->children[i]);
        }
    }

    return arr;
}

// Mount component tree (recursive helper - called from generated code)
void __seen_component_mount_tree(int64_t id) {
    SeenComponentInfo* info = __seen_component_find(id);
    if (!info) return;

    // Mount children first (depth-first)
    for (int i = 0; i < info->child_count; i++) {
        __seen_component_mount_tree(info->children[i]);
    }

    // Set state to mounted
    info->state = SEEN_COMPONENT_MOUNTED;
}

// Unmount component tree (recursive helper - called from generated code)
void __seen_component_unmount_tree(int64_t id) {
    SeenComponentInfo* info = __seen_component_find(id);
    if (!info) return;

    // Set state to unmounted first
    info->state = SEEN_COMPONENT_UNMOUNTED;

    // Unmount children in reverse order
    for (int i = info->child_count - 1; i >= 0; i--) {
        __seen_component_unmount_tree(info->children[i]);
    }
}

// Destroy component tree (recursive helper - called from generated code)
void __seen_component_destroy_tree(int64_t id) {
    SeenComponentInfo* info = __seen_component_find(id);
    if (!info) return;

    // Destroy children first (reverse order)
    for (int i = info->child_count - 1; i >= 0; i--) {
        __seen_component_destroy_tree(info->children[i]);
    }

    // Mark as destroyed
    info->state = SEEN_COMPONENT_DESTROYED;
}

int64_t seen_time_monotonic_nanos(void) {
#ifdef _WIN32
    LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    if (!QueryPerformanceFrequency(&frequency) ||
        !QueryPerformanceCounter(&counter) || frequency.QuadPart <= 0) {
        return -1;
    }
    int64_t seconds = counter.QuadPart / frequency.QuadPart;
    int64_t remainder = counter.QuadPart % frequency.QuadPart;
    return seconds * INT64_C(1000000000) +
        (remainder * INT64_C(1000000000)) / frequency.QuadPart;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return -1;
    return (int64_t)ts.tv_sec * INT64_C(1000000000) + (int64_t)ts.tv_nsec;
#endif
}

int64_t seen_time_system_nanos(void) {
    if (g_seen_deterministic_inputs.enabled) {
        if (!g_seen_deterministic_inputs.valid) return -1;
        return g_seen_deterministic_inputs.epoch_seconds *
            INT64_C(1000000000);
    }
#ifdef _WIN32
    FILETIME file_time;
    ULARGE_INTEGER ticks;
    GetSystemTimeAsFileTime(&file_time);
    ticks.LowPart = file_time.dwLowDateTime;
    ticks.HighPart = file_time.dwHighDateTime;
    const uint64_t unix_epoch_ticks = UINT64_C(116444736000000000);
    if (ticks.QuadPart < unix_epoch_ticks) return -1;
    uint64_t unix_ticks = ticks.QuadPart - unix_epoch_ticks;
    if (unix_ticks > (uint64_t)INT64_MAX / UINT64_C(100)) return -1;
    return (int64_t)(unix_ticks * UINT64_C(100));
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return -1;
    if ((int64_t)ts.tv_sec > INT64_MAX / INT64_C(1000000000)) return -1;
    return (int64_t)ts.tv_sec * INT64_C(1000000000) + (int64_t)ts.tv_nsec;
#endif
}

// Resolve both existing paths through the OS and compare component boundaries.
// Policy and grants remain in native Seen; this adapter only supplies the
// symlink-aware filesystem fact that cannot be derived lexically. Windows is
// explicitly unsupported until native Seen defines drive and UNC root policy.
int32_t seen_deterministic_path_beneath(SeenString root_value,
                                        SeenString path_value) {
#ifdef _WIN32
    (void)root_value;
    (void)path_value;
    return -2;
#else
    char *root_input = seen_runtime_cstring(root_value,
        "deterministic filesystem root");
    char *path_input = seen_runtime_cstring(path_value,
        "deterministic filesystem path");
    char *root = realpath(root_input, NULL);
    char *path = realpath(path_input, NULL);
    seen_runtime_cstring_free(root_input, root_value);
    seen_runtime_cstring_free(path_input, path_value);
    if (!root || !path) {
        free(root);
        free(path);
        return -1;
    }
    size_t root_length = strlen(root);
    int allowed = strcmp(root, path) == 0 ||
        (root_length == 1 && root[0] == '/') ||
        (strncmp(root, path, root_length) == 0 &&
         path[root_length] == '/');
    free(root);
    free(path);
    return allowed ? 1 : 0;
#endif
}

int32_t seen_time_sleep_nanos(int64_t nanoseconds) {
    if (nanoseconds < 0) return 1;
#ifdef _WIN32
    uint64_t milliseconds = ((uint64_t)nanoseconds + UINT64_C(999999)) /
        UINT64_C(1000000);
    while (milliseconds > UINT32_MAX) {
        Sleep(UINT32_MAX);
        milliseconds -= UINT32_MAX;
    }
    Sleep((DWORD)milliseconds);
    return 0;
#else
    struct timespec request = {
        .tv_sec = (time_t)(nanoseconds / INT64_C(1000000000)),
        .tv_nsec = (long)(nanoseconds % INT64_C(1000000000))
    };
    while (nanosleep(&request, &request) != 0) {
        if (errno != EINTR) return 1;
    }
    return 0;
#endif
}

typedef struct {
    bool isOk;
    SeenArray* okStorage;
    SeenArray* errStorage;
} SeenResult;

void seen_result_release_boxed_aggregate(void* value,
    int64_t ok_size, int64_t err_size) {
    SeenResult* result = (SeenResult*)value;
    if (!result) return;
    SeenArray* storage = result->isOk ? result->okStorage : result->errStorage;
    int64_t size = result->isOk ? ok_size : err_size;
    if (size <= 0) return;
    if (!storage || storage->len != 1 ||
        storage->element_size != (int64_t)sizeof(void*) || !storage->data) {
        fprintf(stderr, "seen_result_release_boxed_aggregate: invalid payload\n");
        abort();
    }
    void** slot = (void**)storage->data;
    if (!slot[0]) {
        fprintf(stderr, "seen_result_release_boxed_aggregate: already released\n");
        abort();
    }
    seen_runtime_free_budgeted(slot[0], size);
    slot[0] = NULL;
}

void seen_result_release_boxed_string_ok(void* value) {
    SeenResult* result = (SeenResult*)value;
    if (!result || !result->isOk || !result->okStorage ||
        result->okStorage->len != 1 ||
        result->okStorage->element_size != (int64_t)sizeof(void*) ||
        !result->okStorage->data) {
        fprintf(stderr, "seen_result_release_boxed_string_ok: invalid boxed result\n");
        abort();
    }
    void** slot = (void**)result->okStorage->data;
    if (!slot[0]) {
        fprintf(stderr, "seen_result_release_boxed_string_ok: box was already released\n");
        abort();
    }
    seen_runtime_free_budgeted(slot[0], (int64_t)sizeof(SeenString));
    slot[0] = NULL;
}

/* Consume a complete successful String Result. Bootstrap generic Results
 * store a pointer to a String box; concrete Results store the String inline.
 * Relocate its one existing count before releasing either representation. */
void seen_result_free_string_ok_owned(int64_t word) {
    SeenResult* result = (SeenResult*)(intptr_t)word;
    if (!result || !result->isOk || !result->okStorage ||
        !result->errStorage || result->okStorage == result->errStorage ||
        result->okStorage->len != 1 || result->errStorage->len != 0 ||
        !result->okStorage->data) {
        fputs("seen_result_free_string_ok_owned: invalid successful result\n", stderr);
        abort();
    }
    SeenArray* storage = result->okStorage;
    SeenString value;
    if (storage->element_size == (int64_t)sizeof(SeenString)) {
        memcpy(&value, storage->data, sizeof(value));
        memset(storage->data, 0, sizeof(value));
    } else if (storage->element_size == (int64_t)sizeof(void*)) {
        void* box;
        memcpy(&box, storage->data, sizeof(box));
        if (!box) {
            fputs("seen_result_free_string_ok_owned: missing String box\n", stderr);
            abort();
        }
        memcpy(&value, box, sizeof(value));
        memset(storage->data, 0, sizeof(box));
        seen_inline_storage_free(box, sizeof(value), _Alignof(SeenString));
    } else {
        fputs("seen_result_free_string_ok_owned: invalid String layout\n", stderr);
        abort();
    }
    storage->len = 0;
    seen_string_release_owned(value);
    seen_arr_free(result->okStorage);
    seen_arr_free(result->errStorage);
    seen_pool_free(result, sizeof(*result));
}

typedef struct {
    int64_t requestedBytes;
    int64_t limitBytes;
    int64_t usedBytes;
    SeenString message;
} SeenAllocError;

static int64_t seen_result_ok_i64(int64_t value) {
    SeenArray* ok = seen_arr_new_ptr_ptr();
    seen_arr_push_ptr(ok, (void*)value);
    SeenArray* err = seen_arr_new_ptr_ptr();
    /* A runtime-built Result is a value of its caller: inside a region it
     * comes from the region like the storage arrays above and the Results
     * compiled code builds, since region values are never released one by
     * one (a heap header there leaked on every fallible call). */
    SeenResult* result = (SeenResult*)seen_value_try_malloc((int64_t)sizeof(SeenResult));
    if (!result) seen_oom_abort("Result Ok header", sizeof(SeenResult));
    result->isOk = true;
    result->okStorage = ok;
    result->errStorage = err;
    return (int64_t)result;
}

uint64_t seen_unit_singleton = 0;

void Array_reverse(SeenArray* arr) {
    if (!arr || !arr->data || arr->len <= 1 || arr->element_size <= 0) return;
    uint8_t* bytes = (uint8_t*)arr->data;
    size_t elem = (size_t)arr->element_size;
    uint8_t stack_tmp[64];
    int64_t left = 0;
    int64_t right = arr->len - 1;
    while (left < right) {
        uint8_t* a = bytes + (size_t)left * elem;
        uint8_t* b = bytes + (size_t)right * elem;
        size_t off = 0;
        while (off < elem) {
            size_t chunk = elem - off;
            if (chunk > sizeof(stack_tmp)) chunk = sizeof(stack_tmp);
            memcpy(stack_tmp, a + off, chunk);
            memcpy(a + off, b + off, chunk);
            memcpy(b + off, stack_tmp, chunk);
            off += chunk;
        }
        left++;
        right--;
    }
}

static int64_t seen_result_ok_unit(void) {
    return seen_result_ok_i64((int64_t)&seen_unit_singleton);
}

static int64_t seen_result_err_alloc(int64_t requested_bytes) {
    SeenAllocError* error =
        (SeenAllocError*)seen_value_try_malloc((int64_t)sizeof(SeenAllocError));
    if (!error) seen_oom_abort("AllocError header", sizeof(SeenAllocError));
    error->requestedBytes = requested_bytes;
    error->limitBytes = seen_memory_limit_bytes();
    error->usedBytes = seen_memory_used_bytes();
    /* Static header: consumers release the message whatever the string
     * mode (a headerless C view made release read foreign bytes). */
    SEEN_STATIC_STRING(seen_alloc_budget_text, "Seen allocation budget exceeded");
    error->message = seen_str_make(seen_alloc_budget_text.data,
        (int64_t)sizeof(seen_alloc_budget_text.data) - 1);
    SeenArray* ok = seen_arr_new_ptr_ptr();
    SeenArray* err = seen_arr_new_ptr_ptr();
    seen_arr_push_ptr(err, error);
    SeenResult* result = (SeenResult*)seen_value_try_malloc((int64_t)sizeof(SeenResult));
    if (!result) seen_oom_abort("Result Err header", sizeof(SeenResult));
    result->isOk = false;
    result->okStorage = ok;
    result->errStorage = err;
    return (int64_t)result;
}

// ============================================================================
// Vec<T> Runtime Helpers
// Vec is a simple growable array: { data: ptr, length: i64, capacity: i64 }
// All elements are stored as i64 (class types are pointer-as-int, primitives are direct)
// ============================================================================

typedef struct {
    int64_t* data;
    int64_t length;
    int64_t capacity;
} SeenVec;

static int64_t Vec_checked_bytes(int64_t count, int64_t elem_size,
    const char* context) {
    if (count <= 0) count = 1;
    if (elem_size <= 0 || count > INT64_MAX / elem_size) {
        seen_oom_abort(context, INT64_MAX);
    }
    return count * elem_size;
}

static bool Vec_try_checked_bytes(int64_t count, int64_t elem_size,
    int64_t* bytes_out) {
    SEEN_ALLOCATOR_SCOPE();
    if (count <= 0) count = 1;
    if (elem_size <= 0 || count > INT64_MAX / elem_size) {
        g_seen_memory_allocation_failures++;
        if (bytes_out) *bytes_out = INT64_MAX;
        return false;
    }
    if (bytes_out) *bytes_out = count * elem_size;
    return true;
}

static int64_t Vec_next_capacity(int64_t capacity, const char* context) {
    if (capacity <= 0) return 8;
    if (capacity > INT64_MAX / 2) {
        seen_oom_abort(context, INT64_MAX);
    }
    return capacity * 2;
}

static void* Vec_alloc_data(const void* owner, int64_t count, int64_t elem_size,
    const char* context) {
    int64_t bytes = Vec_checked_bytes(count, elem_size, context);
    void* ptr = seen_container_try_alloc(owner, bytes);
    if (!ptr) seen_oom_abort(context, bytes);
    return ptr;
}

static void* Vec_realloc_data(const void* owner, void* old, int64_t old_count,
    int64_t new_count, int64_t elem_size, const char* context) {
    int64_t old_bytes = Vec_checked_bytes(old_count, elem_size, context);
    int64_t new_bytes = Vec_checked_bytes(new_count, elem_size, context);
    void* ptr = seen_container_try_realloc(owner, old, old_bytes, new_bytes);
    if (!ptr) seen_oom_abort(context, new_bytes);
    return ptr;
}

static bool Vec_try_reserve_raw(const void* owner, void** data, int64_t* capacity,
    int64_t required_capacity, int64_t elem_size, int64_t* requested_out) {
    SEEN_ALLOCATOR_SCOPE();
    if (required_capacity <= *capacity) return true;
    int64_t newCap = *capacity == 0 ? 8 : *capacity;
    while (newCap < required_capacity) {
        if (newCap > INT64_MAX / 2) {
            g_seen_memory_allocation_failures++;
            if (requested_out) *requested_out = INT64_MAX;
            return false;
        }
        newCap *= 2;
    }
    int64_t old_bytes = 0;
    int64_t new_bytes = 0;
    if (!Vec_try_checked_bytes(*capacity, elem_size, &old_bytes) ||
        !Vec_try_checked_bytes(newCap, elem_size, &new_bytes)) {
        if (requested_out) *requested_out = new_bytes;
        return false;
    }
    void* next = seen_container_try_realloc(owner, *data, *data ? old_bytes : 0,
        new_bytes);
    if (!next) {
        if (requested_out) *requested_out = new_bytes;
        return false;
    }
    *data = next;
    *capacity = newCap;
    return true;
}

/* Destroy a Vec and its buffer. A no-op for a Vec in a routed region. */
void Vec_free(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (!vec || seen_container_in_region(vec)) return;
    if (vec->data) {
        seen_runtime_free_budgeted(vec->data,
            Vec_checked_bytes(vec->capacity, (int64_t)sizeof(int64_t), "Vec_free"));
    }
    seen_runtime_free_budgeted(vec, (int64_t)sizeof(SeenVec));
}

void* Vec_new(void) {
    SeenVec* vec = (SeenVec*)seen_container_try_alloc(NULL, sizeof(SeenVec));
    if (!vec) seen_oom_abort("Vec_new header", sizeof(SeenVec));
    vec->data = NULL;
    vec->length = 0;
    vec->capacity = 0;
    return vec;
}

void Vec_push(void* vecPtr, int64_t value) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (vec->length >= vec->capacity) {
        int64_t oldCap = vec->capacity;
        int64_t newCap = Vec_next_capacity(vec->capacity, "Vec_push grow");
        vec->data = (int64_t*)Vec_realloc_data(vec, vec->data, oldCap, newCap,
            (int64_t)sizeof(int64_t), "Vec_push data");
        vec->capacity = newCap;
    }
    vec->data[vec->length++] = value;
}

int64_t Vec_get(void* vecPtr, int64_t index) {
    SeenVec* vec = (SeenVec*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) return 0;
    return vec->data[index];
}

void Vec_set(void* vecPtr, int64_t index, int64_t value) {
    SeenVec* vec = (SeenVec*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) return;
    vec->data[index] = value;
}

int64_t Vec_pop(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (vec->length == 0) return 0;
    vec->length--;
    return vec->data[vec->length];
}

void Vec_clear(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    vec->length = 0;
}

int64_t Vec_capacity(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    return vec->capacity;
}

void Vec_ensureCapacity(void* vecPtr, int64_t capacity) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (capacity <= vec->capacity) return;
    int64_t newCap = vec->capacity == 0 ? 8 : vec->capacity;
    while (newCap < capacity) {
        newCap = Vec_next_capacity(newCap, "Vec_ensureCapacity grow");
    }
    vec->data = (int64_t*)Vec_realloc_data(vec, vec->data, vec->capacity,
        newCap, (int64_t)sizeof(int64_t), "Vec_ensureCapacity data");
    vec->capacity = newCap;
}

static int64_t vec_result_error(int64_t result_word, int64_t requested) {
    SeenResult* result = (SeenResult*)result_word;
    SeenAllocError* error = ((SeenAllocError**)result->errStorage->data)[0];
    error->requestedBytes = requested;
    error->limitBytes = seen_memory_limit_bytes();
    error->usedBytes = seen_memory_used_bytes();
    return result_word;
}

static int64_t vec_result_success(int64_t result_word, void* payload) {
    SeenResult* result = (SeenResult*)result_word;
    SeenArray* occupied = result->errStorage;
    SeenAllocError* error = ((SeenAllocError**)occupied->data)[0];
    seen_str_release(error->message);
    seen_runtime_free_budgeted(error, sizeof(*error));
    ((void**)occupied->data)[0] = payload;
    result->errStorage = result->okStorage;
    result->okStorage = occupied;
    result->isOk = true;
    return result_word;
}

int64_t Vec_tryEnsureCapacity(void* vecPtr, int64_t capacity) {
    SeenVec* vec = (SeenVec*)vecPtr;
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = capacity * (int64_t)sizeof(int64_t);
    if (!vec || !Vec_try_reserve_raw(vec, (void**)&vec->data, &vec->capacity, capacity,
        (int64_t)sizeof(int64_t), &requested)) {
        return vec_result_error(envelope, requested);
    }
    return vec_result_success(envelope, &seen_unit_singleton);
}

/* Vec<T>.tryWithCapacity(n): a new Vec with room for n elements, or the
 * AllocError when the header or storage exceeds the allocation budget. The
 * String and Float layouts keep their constructors' minimum of 8 slots. */
static int64_t vec_try_with_capacity(void* vec, void** data, int64_t* capacity,
    int64_t required, int64_t elem_size, void (*release)(void*)) {
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = required > 0 && required <= INT64_MAX / elem_size
        ? required * elem_size : INT64_MAX;
    if (!vec) return vec_result_error(envelope, (int64_t)sizeof(SeenVec));
    if (!Vec_try_reserve_raw(vec, data, capacity, required, elem_size,
        &requested)) {
        release(vec);
        return vec_result_error(envelope, requested);
    }
    return vec_result_success(envelope, vec);
}

int64_t seen_vec_try_with_capacity(int64_t capacity) {
    SeenVec* vec = (SeenVec*)seen_container_try_alloc(NULL, sizeof(SeenVec));
    if (!vec) return vec_try_with_capacity(NULL, NULL, NULL, 0, 1, Vec_free);
    vec->data = NULL;
    vec->length = 0;
    vec->capacity = 0;
    return vec_try_with_capacity(vec, (void**)&vec->data, &vec->capacity,
        capacity, (int64_t)sizeof(int64_t), Vec_free);
}

int64_t Vec_tryPush(void* vecPtr, int64_t value) {
    SeenVec* vec = (SeenVec*)vecPtr;
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = (int64_t)sizeof(int64_t);
    if (!vec || !Vec_try_reserve_raw(vec, (void**)&vec->data, &vec->capacity,
        vec->length + 1, (int64_t)sizeof(int64_t), &requested)) {
        return vec_result_error(envelope, requested);
    }
    vec->data[vec->length++] = value;
    return vec_result_success(envelope, &seen_unit_singleton);
}

// Generated owning calls transfer the input on both success and failure.
// The erased non-owning ABI above remains available for scalar callers.
int64_t Vec_tryPushOwned(void* vecPtr, int64_t value,
    void (*drop_value)(int64_t)) {
    SeenVec* vec = (SeenVec*)vecPtr;
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = sizeof(int64_t);
    if (!vec || !Vec_try_reserve_raw(vec, (void**)&vec->data, &vec->capacity,
        vec->length + 1, sizeof(int64_t), &requested)) {
        if (drop_value && value) drop_value(value);
        return vec_result_error(envelope, requested);
    }
    vec->data[vec->length++] = value;
    return vec_result_success(envelope, &seen_unit_singleton);
}

// Vec<Int> utility methods

int64_t Vec_contains(void* vecPtr, int64_t value) {
    SeenVec* vec = (SeenVec*)vecPtr;
    for (int64_t i = 0; i < vec->length; i++) {
        if (vec->data[i] == value) return 1;
    }
    return 0;
}

int64_t Vec_indexOf(void* vecPtr, int64_t value) {
    SeenVec* vec = (SeenVec*)vecPtr;
    for (int64_t i = 0; i < vec->length; i++) {
        if (vec->data[i] == value) return i;
    }
    return -1;
}

void Vec_reverse(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    int64_t left = 0, right = vec->length - 1;
    while (left < right) {
        int64_t tmp = vec->data[left];
        vec->data[left] = vec->data[right];
        vec->data[right] = tmp;
        left++;
        right--;
    }
}

int64_t Vec_remove(void* vecPtr, int64_t index) {
    SeenVec* vec = (SeenVec*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) return 0;
    int64_t removed = vec->data[index];
    for (int64_t i = index; i < vec->length - 1; i++) {
        vec->data[i] = vec->data[i + 1];
    }
    vec->length--;
    return removed;
}

void Vec_insert(void* vecPtr, int64_t index, int64_t value) {
    SeenVec* vec = (SeenVec*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK_INSERT("Vec", index, vec->length);
    if (index < 0 || index > vec->length) return;
    if (vec->length >= vec->capacity) {
        int64_t oldCap = vec->capacity;
        int64_t newCap = Vec_next_capacity(vec->capacity, "Vec_insert grow");
        vec->data = (int64_t*)Vec_realloc_data(vec, vec->data, oldCap, newCap,
            (int64_t)sizeof(int64_t), "Vec_insert data");
        vec->capacity = newCap;
    }
    for (int64_t i = vec->length; i > index; i--) {
        vec->data[i] = vec->data[i - 1];
    }
    vec->data[index] = value;
    vec->length++;
}

int64_t Vec_first(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (vec->length == 0) return 0;
    return vec->data[0];
}

int64_t Vec_last(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (vec->length == 0) return 0;
    return vec->data[vec->length - 1];
}

static inline void Vec_swap_i64(int64_t* a, int64_t* b) {
    int64_t tmp = *a;
    *a = *b;
    *b = tmp;
}

static void Vec_insertion_sort_i64(int64_t* data, int64_t low, int64_t high) {
    for (int64_t i = low + 1; i <= high; i++) {
        int64_t value = data[i];
        int64_t j = i - 1;
        while (j >= low && data[j] > value) {
            data[j + 1] = data[j];
            j--;
        }
        data[j + 1] = value;
    }
}

static int64_t Vec_partition_i64(int64_t* data, int64_t low, int64_t high) {
    int64_t mid = low + (high - low) / 2;
    if (data[mid] < data[low]) Vec_swap_i64(&data[mid], &data[low]);
    if (data[high] < data[low]) Vec_swap_i64(&data[high], &data[low]);
    if (data[high] < data[mid]) Vec_swap_i64(&data[high], &data[mid]);
    Vec_swap_i64(&data[mid], &data[high - 1]);
    int64_t pivot = data[high - 1];
    int64_t i = low;
    int64_t j = high - 1;
    for (;;) {
        while (data[++i] < pivot) {}
        while (data[--j] > pivot) {}
        if (i >= j) break;
        Vec_swap_i64(&data[i], &data[j]);
    }
    Vec_swap_i64(&data[i], &data[high - 1]);
    return i;
}

static void Vec_sort_helper(int64_t* data, int64_t low, int64_t high) {
    while (high - low > 16) {
        int64_t pivot = Vec_partition_i64(data, low, high);
        if (pivot - low < high - pivot) {
            Vec_sort_helper(data, low, pivot - 1);
            low = pivot + 1;
        } else {
            Vec_sort_helper(data, pivot + 1, high);
            high = pivot - 1;
        }
    }
    Vec_insertion_sort_i64(data, low, high);
}

void Vec_sort(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (vec->length <= 1) return;
    Vec_sort_helper(vec->data, 0, vec->length - 1);
}

/* Copy/move into a real Array descriptor and aligned buffer. Copying a
 * String snapshot acquires counts; draining transfers existing counts and
 * owners, then empties the Vec only after the destination is complete. */
static SeenArray* Vec_array_copy(void* vecPtr, int64_t native_width,
    int64_t width, int32_t floating, bool strings, bool transfer,
    int64_t* requested) {
    if (!vecPtr || (native_width != 8 && native_width != 16) ||
        (width != 1 && width != 2 && width != 4 && width != 8 && width != 16) ||
        (strings && (native_width != 16 || width != 16)) ||
        (!strings && (native_width != 8 || width == 16)) ||
        (floating != 0 && (floating != 1 || width != 4))) {
        *requested = INT64_MAX; return NULL;
    }
    /* The three Vec layouts share this prefix; memcpy avoids typed pointer
       aliasing between their int64_t*, double* and SeenString* fields. */
    struct { void* data; int64_t length; int64_t capacity; } vec;
    memcpy(&vec, vecPtr, sizeof(vec));
    int64_t capacity = vec.length > 0 ? vec.length : 1;
    int64_t bytes = 0;
    if (vec.length < 0 || vec.length > vec.capacity ||
        vec.length > INT64_MAX / native_width ||
        (vec.length > 0 && !vec.data) ||
        !Vec_try_checked_bytes(capacity, width, &bytes)) {
        *requested = INT64_MAX; return NULL;
    }
    *requested = sizeof(SeenArray);
    SeenArray* result = seen_value_try_malloc(sizeof(SeenArray));
    if (!result) return NULL;
    result->len = 0; result->cap = capacity; result->element_size = width;
    *requested = bytes;
    result->data = seen_owner_try_alloc(result, bytes, 32);
    if (!result->data) {
        seen_runtime_free_budgeted(result, sizeof(SeenArray));
        return NULL;
    }
    if (strings) {
        if (vec.length > 0)
            memcpy(result->data, vec.data, (size_t)vec.length * sizeof(SeenString));
        if (!transfer && seen_string_rc_active()) {
            SeenString* items = result->data;
            for (int64_t i = 0; i < vec.length; ++i) seen_str_retain(items[i]);
        }
    } else {
        for (int64_t i = 0; i < vec.length; ++i) {
            uint64_t word;
            memcpy(&word, (char*)vec.data + i * native_width, sizeof(word));
            seen_array_store_native_word((char*)result->data + i * width,
                width, floating, word);
        }
    }
    result->len = vec.length;
    if (transfer) {
        if (vec.length > 0) memset(vec.data, 0, (size_t)vec.length * native_width);
        int64_t empty = 0;
        memcpy((char*)vecPtr + sizeof(void*), &empty, sizeof(empty));
    }
    return result;
}

void* Vec_toArray_layout(void* vecPtr, int64_t width, int32_t floating) {
    int64_t requested = 0;
    SeenArray* result = Vec_array_copy(vecPtr, 8, width, floating, false, false, &requested);
    if (!result) seen_oom_abort("Vec.toArray", requested);
    return result;
}

int64_t Vec_tryToArray_layout(void* vecPtr, int64_t width, int32_t floating) {
    int64_t requested = 0;
    SeenArray* result = Vec_array_copy(vecPtr, 8, width, floating, false, false, &requested);
    return result ? seen_result_ok_i64((int64_t)result) : seen_result_err_alloc(requested);
}

void* Vec_drain_layout(void* vecPtr, int64_t width, int32_t floating) {
    int64_t requested = 0;
    SeenArray* result = Vec_array_copy(vecPtr, 8, width, floating, false, true, &requested);
    if (!result) seen_oom_abort("Vec.drain", requested);
    return result;
}

void* Vec_drain(void* vecPtr) { return Vec_drain_layout(vecPtr, 8, 0); }
void* Vec_drain_float(void* vecPtr) { return Vec_drain_layout(vecPtr, 8, 0); }
void* Vec_drain_str(void* vecPtr) {
    int64_t requested = 0;
    SeenArray* result = Vec_array_copy(vecPtr, 16, 16, 0, true, true, &requested);
    if (!result) seen_oom_abort("Vec.drain", requested);
    return result;
}

void* Vec_toArray(void* vecPtr) {
    return Vec_toArray_layout(vecPtr, 8, 0);
}

int64_t Vec_tryToArray(void* vecPtr) {
    return Vec_tryToArray_layout(vecPtr, 8, 0);
}

int64_t Vec_len(void* vecPtr) {
    SeenVec* vec = (SeenVec*)vecPtr;
    return vec->length;
}

// ============================================================================
// BTreeMap<K,V> Runtime Helpers - sorted contiguous tables
// BTreeMap keeps entries sorted by key so lookups/removals use binary search and
// key/value iteration is deterministic.
// Layout remains { entries: ptr, capacity: i64, length: i64 } for generated IR.
// ============================================================================

typedef struct {
    int64_t key;
    int64_t value;
} BTreeMapEntry;

typedef struct {
    BTreeMapEntry* entries;
    int64_t capacity;
    int64_t length;
    void (*drop_key)(int64_t);
    void (*drop_value)(int64_t);
} SeenBTreeMap;

static int64_t BTreeMap_checked_bytes(int64_t count, int64_t elem_size, const char* context) {
    if (count <= 0) count = 1;
    if (elem_size <= 0 || count > INT64_MAX / elem_size) {
        seen_oom_abort(context, INT64_MAX);
    }
    return count * elem_size;
}

static void* BTreeMap_alloc_entries(const void* owner, int64_t count, int64_t elem_size,
    const char* context) {
    int64_t bytes = BTreeMap_checked_bytes(count, elem_size, context);
    void* ptr = seen_container_try_alloc(owner, bytes);
    if (!ptr) seen_oom_abort(context, bytes);
    return ptr;
}

static void* BTreeMap_grow_entries(const void* owner, void* old, int64_t old_count,
    int64_t new_count, int64_t elem_size, const char* context) {
    int64_t old_bytes = BTreeMap_checked_bytes(old_count, elem_size, context);
    int64_t new_bytes = BTreeMap_checked_bytes(new_count, elem_size, context);
    void* ptr = seen_container_try_realloc(owner, old, old_bytes, new_bytes);
    if (!ptr) seen_oom_abort(context, new_bytes);
    return ptr;
}

static int64_t BTreeMap_next_capacity(int64_t capacity, const char* context) {
    if (capacity <= 0) return 16;
    if (capacity > INT64_MAX / 2) seen_oom_abort(context, INT64_MAX);
    return capacity * 2;
}

static int64_t BTreeMap_find_i64(BTreeMapEntry* entries, int64_t length,
    int64_t key, bool* found) {
    int64_t low = 0;
    int64_t high = length;
    while (low < high) {
        int64_t mid = low + (high - low) / 2;
        if (entries[mid].key < key) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    *found = low < length && entries[low].key == key;
    return low;
}

static int BTreeMap_compare_string(SeenString a, SeenString b) {
    int64_t min_len = seen_str_len(a) < seen_str_len(b) ? seen_str_len(a) : seen_str_len(b);
    if (min_len > 0) {
        int cmp = memcmp(seen_str_ptr(&a), seen_str_ptr(&b), (size_t)min_len);
        if (cmp < 0) return -1;
        if (cmp > 0) return 1;
    }
    if (seen_str_len(a) == seen_str_len(b)) return 0;
    return seen_str_len(a) < seen_str_len(b) ? -1 : 1;
}

// Helper: create Option<V> as Some(value) or None
static int64_t BTreeMap_make_some(int64_t value) {
    // Option layout: { i1 hasValue, i64 value }
    /* The compiler Option heap ABI: a 24-byte pool box, released by
     * compiler-emitted code with seen_pool_free(box, 24). */
    uint8_t* opt = (uint8_t*)seen_pool_alloc(24);
    *opt = 1;  // hasValue = true
    /* Compiler-built Bool? boxes are { i1, i1 } (payload at byte 1) and
     * __seen_nullable_unwrap_bool reads byte 1; byte 1 is padding in the
     * { i1, i64 } layout, so mirror a Bool payload there for those readers. */
    opt[1] = (uint8_t)(value != 0);
    *(int64_t*)(opt + 8) = value;
    return (int64_t)opt;
}

static int64_t BTreeMap_make_none(void) {
    uint8_t* opt = (uint8_t*)seen_pool_alloc(24);
    *opt = 0;  // hasValue = false
    return (int64_t)opt;
}

/* 0.24 WP-7: a native lookup or removal returns an Option box; for a niche
 * `C?` element the compiler takes the payload out (0 for None) and releases
 * the box here, where its 24-byte pool size is known. */
int64_t seen_option_box_into_niche(int64_t box) {
    if (!box) return 0;
    uint8_t* opt = (uint8_t*)(uintptr_t)box;
    int64_t payload = 0;
    if (opt[0] == 1) memcpy(&payload, opt + 8, sizeof(payload));
    seen_pool_free(opt, 24);
    return payload;
}

void BTreeMap_clear(void* mapPtr);
void BTreeMap_clear_str(void* mapPtr);
void BTreeMap_clear_str_str(void* mapPtr);
void BTreeMap_clear_int_str(void* mapPtr);

static SeenString BTreeMap_keep_string(const void* owner, SeenString value) {
    SeenString kept;
    int64_t requested = 0;
    if (!seen_container_try_keep_string(owner, value, &kept, &requested))
        seen_oom_abort("BTreeMap string copy", requested);
    return kept;
}

static void BTreeMap_release_string(SeenString value) {
    if (seen_string_rc_active()) seen_str_release(value);
}

void* BTreeMap_new(void) {
    SeenBTreeMap* map = (SeenBTreeMap*)seen_container_try_alloc(NULL, sizeof(SeenBTreeMap));
    if (!map) seen_oom_abort("BTreeMap_new header", sizeof(SeenBTreeMap));
    map->capacity = 16;
    map->entries = (BTreeMapEntry*)BTreeMap_alloc_entries(map,
        map->capacity, (int64_t)sizeof(BTreeMapEntry), "BTreeMap_new entries");
    map->length = 0;
    map->drop_key = NULL;
    map->drop_value = NULL;
    return map;
}

bool BTreeMap_insert(void* mapPtr, int64_t key, int64_t value) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_i64(map->entries, map->length, key, &found);
    if (found) {
        int64_t kept = value;
        int64_t previous = map->entries[index].value;
        map->entries[index].value = kept;
        if (map->drop_value) map->drop_value(previous);
        if (map->drop_key) map->drop_key(key);
        return false;
    }
    if (map->length >= map->capacity) {
        int64_t capacity = BTreeMap_next_capacity(map->capacity, "BTreeMap_insert grow");
        BTreeMapEntry* entries = (BTreeMapEntry*)BTreeMap_grow_entries(map,
            map->entries, map->capacity, capacity, sizeof(BTreeMapEntry), "BTreeMap_insert entries");
        map->entries = entries;
        map->capacity = capacity;
    }
    int64_t kept_key = key;
    int64_t kept_value = value;
    if (index < map->length) {
        memmove(&map->entries[index + 1], &map->entries[index],
            (size_t)(map->length - index) * sizeof(BTreeMapEntry));
    }
    map->entries[index].key = kept_key;
    map->entries[index].value = kept_value;
    map->length++;
    return true;
}

int64_t BTreeMap_get(void* mapPtr, int64_t key) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_i64(map->entries, map->length, key, &found);
    if (found) {
        return BTreeMap_make_some(map->entries[index].value);
    }
    return BTreeMap_make_none();
}

int64_t BTreeMap_getOrDefault(void* mapPtr, int64_t key, int64_t defaultValue) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_i64(map->entries, map->length, key, &found);
    if (found) {
        return map->entries[index].value;
    }
    return defaultValue;
}

int64_t BTreeMap_getUnchecked(void* mapPtr, int64_t key) {
    return BTreeMap_getOrDefault(mapPtr, key, 0);
}

bool BTreeMap_containsKey(void* mapPtr, int64_t key) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    bool found = false;
    BTreeMap_find_i64(map->entries, map->length, key, &found);
    return found;
}

SeenArray* BTreeMap_keys(void* mapPtr) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_i64(array, map->entries[i].key);
    }
    return array;
}

SeenArray* BTreeMap_values(void* mapPtr) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_i64(array, map->entries[i].value);
    }
    return array;
}

int64_t BTreeMap_remove(void* mapPtr, int64_t key) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_i64(map->entries, map->length, key, &found);
    if (found) {
        int64_t stored_key = map->entries[index].key;
        int64_t value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeMapEntry));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeMapEntry));
        if (map->drop_key) map->drop_key(stored_key);
        return BTreeMap_make_some(value);
    }
    return BTreeMap_make_none();
}

int64_t BTreeMap_removeOrDefault(void* mapPtr, int64_t key, int64_t defaultValue) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_i64(map->entries, map->length, key, &found);
    if (found) {
        int64_t stored_key = map->entries[index].key;
        int64_t value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeMapEntry));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeMapEntry));
        if (map->drop_key) map->drop_key(stored_key);
        if (defaultValue && map->drop_value) map->drop_value(defaultValue);
        return value;
    }
    return defaultValue;
}

int64_t BTreeMap_removeUnchecked(void* mapPtr, int64_t key) {
    return BTreeMap_removeOrDefault(mapPtr, key, 0);
}

/* All four BTreeMap layouts retain the public {entries,capacity,length}
 * prefix and store the owning word callbacks after it. String ownership is
 * intrinsic to the selected layout. Arena headers/buffers remain routed;
 * clearing/freeing still releases any heap-backed entry payloads. */
typedef struct {
    void* entries;
    int64_t capacity;
    int64_t length;
    void (*drop_key)(int64_t);
    void (*drop_value)(int64_t);
} SeenBTreeMapLayout;

void BTreeMap_setDropCallbacks(void* mapPtr, void (*drop_key)(int64_t),
    void (*drop_value)(int64_t)) {
    SeenBTreeMapLayout* map = (SeenBTreeMapLayout*)mapPtr;
    if (!map) return;
    /* An erased call cannot discard a previously established owner type. */
    if (drop_key) map->drop_key = drop_key;
    if (drop_value) map->drop_value = drop_value;
}

static void BTreeMap_destroy(void* mapPtr, int64_t entry_size) {
    SeenBTreeMapLayout* map = (SeenBTreeMapLayout*)mapPtr;
    if (!map || seen_container_in_region(map)) return;
    seen_runtime_free_budgeted(map->entries,
        BTreeMap_checked_bytes(map->capacity, entry_size, "BTreeMap_free entries"));
    seen_runtime_free_budgeted(map, (int64_t)sizeof(SeenBTreeMapLayout));
}

void BTreeMap_free(void* mapPtr) {
    BTreeMap_clear(mapPtr);
    BTreeMap_destroy(mapPtr, (int64_t)sizeof(BTreeMapEntry));
}

void BTreeMap_clear(void* mapPtr) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    if (!map) return;
    int64_t length = map->length;
    map->length = 0;
    for (int64_t i = 0; i < length; i++) {
        int64_t key = map->entries[i].key;
        int64_t value = map->entries[i].value;
        memset(&map->entries[i], 0, sizeof(BTreeMapEntry));
        if (map->drop_key) map->drop_key(key);
        if (map->drop_value) map->drop_value(value);
    }
}

// ============================================================================
// Vec with String elements
// Vec_str stores SeenString values (16 bytes each: len + data ptr)
// ============================================================================

typedef struct {
    SeenString* data;
    int64_t length;
    int64_t capacity;
} SeenVecStr;

void Vec_free_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    if (!vec) return;
    if (seen_string_rc_active()) {
        for (int64_t i = 0; i < vec->length; i++) seen_str_release(vec->data[i]);
    }
    vec->length = 0;
    if (seen_container_in_region(vec)) return;
    if (vec->data) {
        seen_runtime_free_budgeted(vec->data,
            Vec_checked_bytes(vec->capacity, (int64_t)sizeof(SeenString), "Vec_free_str"));
    }
    seen_runtime_free_budgeted(vec, (int64_t)sizeof(SeenVecStr));
}

void* Vec_new_str(void) {
    SeenVecStr* vec = (SeenVecStr*)seen_container_try_alloc(NULL, sizeof(SeenVecStr));
    if (!vec) seen_oom_abort("Vec_new_str header", sizeof(SeenVecStr));
    vec->capacity = 8;
    vec->data = (SeenString*)Vec_alloc_data(vec, vec->capacity,
        (int64_t)sizeof(SeenString), "Vec_new_str data");
    vec->length = 0;
    return vec;
}

void Vec_push_str(void* vecPtr, SeenString value) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    if (vec->length >= vec->capacity) {
        int64_t oldCap = vec->capacity;
        vec->capacity = Vec_next_capacity(vec->capacity, "Vec_push_str grow");
        vec->data = (SeenString*)Vec_realloc_data(vec, vec->data, oldCap,
            vec->capacity, (int64_t)sizeof(SeenString), "Vec_push_str data");
    }
    SeenString kept;
    int64_t requested = 0;
    if (!seen_container_try_keep_string(vec, value, &kept, &requested))
        seen_oom_abort("Vec String copy", requested);
    vec->data[vec->length++] = kept;
}

int64_t Vec_tryEnsureCapacity_str(void* vecPtr, int64_t capacity) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = capacity * (int64_t)sizeof(SeenString);
    if (!vec || !Vec_try_reserve_raw(vec, (void**)&vec->data, &vec->capacity, capacity,
        (int64_t)sizeof(SeenString), &requested)) {
        return vec_result_error(envelope, requested);
    }
    return vec_result_success(envelope, &seen_unit_singleton);
}

int64_t seen_vec_try_with_capacity_str(int64_t capacity) {
    SeenVecStr* vec = (SeenVecStr*)seen_container_try_alloc(NULL, sizeof(SeenVecStr));
    if (!vec) return vec_try_with_capacity(NULL, NULL, NULL, 0, 1, Vec_free_str);
    vec->data = NULL;
    vec->length = 0;
    vec->capacity = 0;
    return vec_try_with_capacity(vec, (void**)&vec->data, &vec->capacity,
        capacity > 8 ? capacity : 8, (int64_t)sizeof(SeenString), Vec_free_str);
}

int64_t Vec_tryPush_str(void* vecPtr, SeenString value) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = (int64_t)sizeof(SeenString);
    if (!vec) return vec_result_error(envelope, requested);
    SeenString kept;
    if (!seen_container_try_keep_string(vec, value, &kept, &requested))
        return vec_result_error(envelope, requested);
    if (vec->length == INT64_MAX ||
        !Vec_try_reserve_raw(vec, (void**)&vec->data, &vec->capacity,
        vec->length + 1, (int64_t)sizeof(SeenString), &requested)) {
        if (seen_string_rc_active()) seen_str_release(kept);
        return vec_result_error(envelope, requested);
    }
    vec->data[vec->length++] = kept;
    return vec_result_success(envelope, &seen_unit_singleton);
}

SeenString Vec_get_str(void* vecPtr, int64_t index) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) {
        SeenString empty = {0, NULL};
        return empty;
    }
    return vec->data[index];
}

int64_t Vec_len_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    return vec->length;
}

int64_t Vec_capacity_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    return vec->capacity;
}

void Vec_ensureCapacity_str(void* vecPtr, int64_t capacity) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    if (capacity <= vec->capacity) return;
    int64_t newCap = vec->capacity == 0 ? 8 : vec->capacity;
    while (newCap < capacity) {
        newCap = Vec_next_capacity(newCap, "Vec_ensureCapacity_str grow");
    }
    vec->data = (SeenString*)Vec_realloc_data(vec, vec->data, vec->capacity,
        newCap, (int64_t)sizeof(SeenString), "Vec_ensureCapacity_str data");
    vec->capacity = newCap;
}

void Vec_set_str(void* vecPtr, int64_t index, SeenString value) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) return;
    SeenString kept;
    int64_t requested = 0;
    if (!seen_container_try_keep_string(vec, value, &kept, &requested))
        seen_oom_abort("Vec String copy", requested);
    if (seen_string_rc_active()) seen_str_release(vec->data[index]);
    vec->data[index] = kept;
}

SeenString Vec_pop_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    if (vec->length == 0) {
        SeenString empty = {0, NULL};
        return empty;
    }
    vec->length--;
    return vec->data[vec->length];
}

void Vec_clear_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    if (seen_string_rc_active()) {
        for (int64_t i = 0; i < vec->length; i++) seen_str_release(vec->data[i]);
    }
    vec->length = 0;
}

// Vec<String> utility methods

int64_t Vec_contains_str(void* vecPtr, SeenString value) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    for (int64_t i = 0; i < vec->length; i++) {
        if (seen_str_eq_ss(vec->data[i], value)) return 1;
    }
    return 0;
}

int64_t Vec_indexOf_str(void* vecPtr, SeenString value) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    for (int64_t i = 0; i < vec->length; i++) {
        if (seen_str_eq_ss(vec->data[i], value)) return i;
    }
    return -1;
}

void Vec_reverse_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    int64_t left = 0, right = vec->length - 1;
    while (left < right) {
        SeenString tmp = vec->data[left];
        vec->data[left] = vec->data[right];
        vec->data[right] = tmp;
        left++;
        right--;
    }
}

SeenString Vec_remove_str(void* vecPtr, int64_t index) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) {
        SeenString empty = {0, NULL};
        return empty;
    }
    SeenString removed = vec->data[index];
    for (int64_t i = index; i < vec->length - 1; i++) {
        vec->data[i] = vec->data[i + 1];
    }
    vec->length--;
    return removed;
}

void Vec_insert_str(void* vecPtr, int64_t index, SeenString value) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK_INSERT("Vec", index, vec->length);
    if (index < 0 || index > vec->length) return;
    if (vec->length >= vec->capacity) {
        int64_t oldCap = vec->capacity;
        vec->capacity = Vec_next_capacity(vec->capacity, "Vec_insert_str grow");
        vec->data = (SeenString*)Vec_realloc_data(vec, vec->data, oldCap,
            vec->capacity, (int64_t)sizeof(SeenString), "Vec_insert_str data");
    }
    for (int64_t i = vec->length; i > index; i--) {
        vec->data[i] = vec->data[i - 1];
    }
    SeenString kept;
    int64_t requested = 0;
    if (!seen_container_try_keep_string(vec, value, &kept, &requested))
        seen_oom_abort("Vec String copy", requested);
    vec->data[index] = kept;
    vec->length++;
}

SeenString Vec_first_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    if (vec->length == 0) {
        SeenString empty = {0, NULL};
        return empty;
    }
    return vec->data[0];
}

SeenString Vec_last_str(void* vecPtr) {
    SeenVecStr* vec = (SeenVecStr*)vecPtr;
    if (vec->length == 0) {
        SeenString empty = {0, NULL};
        return empty;
    }
    return vec->data[vec->length - 1];
}

void* Vec_toArray_str(void* vecPtr) {
    int64_t requested = 0;
    SeenArray* result = Vec_array_copy(vecPtr, 16, 16, 0, true, false, &requested);
    if (!result) seen_oom_abort("Vec.toArray", requested);
    return result;
}

int64_t Vec_tryToArray_str(void* vecPtr) {
    int64_t requested = 0;
    SeenArray* result = Vec_array_copy(vecPtr, 16, 16, 0, true, false, &requested);
    return result ? seen_result_ok_i64((int64_t)result) : seen_result_err_alloc(requested);
}

// ============================================================================
// Vec with Float elements
// Vec_float stores double values (8 bytes each)
// ============================================================================

typedef struct {
    double* data;
    int64_t length;
    int64_t capacity;
} SeenVecFloat;

void Vec_free_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    if (!vec || seen_container_in_region(vec)) return;
    if (vec->data) {
        seen_runtime_free_budgeted(vec->data,
            Vec_checked_bytes(vec->capacity, (int64_t)sizeof(double), "Vec_free_float"));
    }
    seen_runtime_free_budgeted(vec, (int64_t)sizeof(SeenVecFloat));
}

void* Vec_new_float(void) {
    SeenVecFloat* vec = (SeenVecFloat*)seen_container_try_alloc(NULL, sizeof(SeenVecFloat));
    if (!vec) seen_oom_abort("Vec_new_float header", sizeof(SeenVecFloat));
    vec->capacity = 8;
    vec->data = (double*)Vec_alloc_data(vec, vec->capacity,
        (int64_t)sizeof(double), "Vec_new_float data");
    vec->length = 0;
    return vec;
}

void Vec_push_float(void* vecPtr, double value) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    if (vec->length >= vec->capacity) {
        int64_t oldCap = vec->capacity;
        vec->capacity = Vec_next_capacity(vec->capacity,
            "Vec_push_float grow");
        vec->data = (double*)Vec_realloc_data(vec, vec->data, oldCap,
            vec->capacity, (int64_t)sizeof(double), "Vec_push_float data");
    }
    vec->data[vec->length++] = value;
}

int64_t Vec_tryEnsureCapacity_float(void* vecPtr, int64_t capacity) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = capacity * (int64_t)sizeof(double);
    if (!vec || !Vec_try_reserve_raw(vec, (void**)&vec->data, &vec->capacity, capacity,
        (int64_t)sizeof(double), &requested)) {
        return vec_result_error(envelope, requested);
    }
    return vec_result_success(envelope, &seen_unit_singleton);
}

int64_t seen_vec_try_with_capacity_float(int64_t capacity) {
    SeenVecFloat* vec = (SeenVecFloat*)seen_container_try_alloc(NULL, sizeof(SeenVecFloat));
    if (!vec) return vec_try_with_capacity(NULL, NULL, NULL, 0, 1, Vec_free_float);
    vec->data = NULL;
    vec->length = 0;
    vec->capacity = 0;
    return vec_try_with_capacity(vec, (void**)&vec->data, &vec->capacity,
        capacity > 8 ? capacity : 8, (int64_t)sizeof(double), Vec_free_float);
}

int64_t Vec_tryPush_float(void* vecPtr, double value) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    int64_t envelope = seen_result_err_alloc(1);
    int64_t requested = (int64_t)sizeof(double);
    if (!vec || !Vec_try_reserve_raw(vec, (void**)&vec->data, &vec->capacity,
        vec->length + 1, (int64_t)sizeof(double), &requested)) {
        return vec_result_error(envelope, requested);
    }
    vec->data[vec->length++] = value;
    return vec_result_success(envelope, &seen_unit_singleton);
}

double Vec_get_float(void* vecPtr, int64_t index) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) return 0.0;
    return vec->data[index];
}

void Vec_set_float(void* vecPtr, int64_t index, double value) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) return;
    vec->data[index] = value;
}

double Vec_pop_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    if (vec->length == 0) return 0.0;
    vec->length--;
    return vec->data[vec->length];
}

void Vec_clear_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    vec->length = 0;
}

int64_t Vec_len_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    return vec->length;
}

int64_t Vec_capacity_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    return vec->capacity;
}

void Vec_ensureCapacity_float(void* vecPtr, int64_t capacity) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    if (capacity <= vec->capacity) return;
    int64_t newCap = vec->capacity == 0 ? 8 : vec->capacity;
    while (newCap < capacity) {
        newCap = Vec_next_capacity(newCap, "Vec_ensureCapacity_float grow");
    }
    vec->data = (double*)Vec_realloc_data(vec, vec->data, vec->capacity,
        newCap, (int64_t)sizeof(double), "Vec_ensureCapacity_float data");
    vec->capacity = newCap;
}

int64_t Vec_contains_float(void* vecPtr, double value) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    for (int64_t i = 0; i < vec->length; i++) {
        if (vec->data[i] == value) return 1;
    }
    return 0;
}

int64_t Vec_indexOf_float(void* vecPtr, double value) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    for (int64_t i = 0; i < vec->length; i++) {
        if (vec->data[i] == value) return i;
    }
    return -1;
}

void Vec_reverse_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    int64_t left = 0, right = vec->length - 1;
    while (left < right) {
        double tmp = vec->data[left];
        vec->data[left] = vec->data[right];
        vec->data[right] = tmp;
        left++;
        right--;
    }
}

double Vec_remove_float(void* vecPtr, int64_t index) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK("Vec", index, vec->length);
    if (index < 0 || index >= vec->length) return 0.0;
    double removed = vec->data[index];
    for (int64_t i = index; i < vec->length - 1; i++) {
        vec->data[i] = vec->data[i + 1];
    }
    vec->length--;
    return removed;
}

void Vec_insert_float(void* vecPtr, int64_t index, double value) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    SEEN_BOUNDS_STRICT_CHECK_INSERT("Vec", index, vec->length);
    if (index < 0 || index > vec->length) return;
    if (vec->length >= vec->capacity) {
        int64_t oldCap = vec->capacity;
        vec->capacity = Vec_next_capacity(vec->capacity,
            "Vec_insert_float grow");
        vec->data = (double*)Vec_realloc_data(vec, vec->data, oldCap,
            vec->capacity, (int64_t)sizeof(double), "Vec_insert_float data");
    }
    for (int64_t i = vec->length; i > index; i--) {
        vec->data[i] = vec->data[i - 1];
    }
    vec->data[index] = value;
    vec->length++;
}

double Vec_first_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    if (vec->length == 0) return 0.0;
    return vec->data[0];
}

double Vec_last_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    if (vec->length == 0) return 0.0;
    return vec->data[vec->length - 1];
}

static inline void Vec_swap_f64(double* a, double* b) {
    double tmp = *a;
    *a = *b;
    *b = tmp;
}

static void Vec_insertion_sort_f64(double* data, int64_t low, int64_t high) {
    for (int64_t i = low + 1; i <= high; i++) {
        double value = data[i];
        int64_t j = i - 1;
        while (j >= low && data[j] > value) {
            data[j + 1] = data[j];
            j--;
        }
        data[j + 1] = value;
    }
}

static int64_t Vec_partition_f64(double* data, int64_t low, int64_t high) {
    int64_t mid = low + (high - low) / 2;
    if (data[mid] < data[low]) Vec_swap_f64(&data[mid], &data[low]);
    if (data[high] < data[low]) Vec_swap_f64(&data[high], &data[low]);
    if (data[high] < data[mid]) Vec_swap_f64(&data[high], &data[mid]);
    Vec_swap_f64(&data[mid], &data[high - 1]);
    double pivot = data[high - 1];
    int64_t i = low;
    int64_t j = high - 1;
    for (;;) {
        while (data[++i] < pivot) {}
        while (data[--j] > pivot) {}
        if (i >= j) break;
        Vec_swap_f64(&data[i], &data[j]);
    }
    Vec_swap_f64(&data[i], &data[high - 1]);
    return i;
}

static void Vec_sort_float_helper(double* data, int64_t low, int64_t high) {
    while (high - low > 16) {
        int64_t pivot = Vec_partition_f64(data, low, high);
        if (pivot - low < high - pivot) {
            Vec_sort_float_helper(data, low, pivot - 1);
            low = pivot + 1;
        } else {
            Vec_sort_float_helper(data, pivot + 1, high);
            high = pivot - 1;
        }
    }
    Vec_insertion_sort_f64(data, low, high);
}

void Vec_sort_float(void* vecPtr) {
    SeenVecFloat* vec = (SeenVecFloat*)vecPtr;
    if (vec->length <= 1) return;
    Vec_sort_float_helper(vec->data, 0, vec->length - 1);
}

void* Vec_toArray_float(void* vecPtr) {
    return Vec_toArray_layout(vecPtr, 8, 0);
}

// String.split() heap-allocated wrapper
void* String_split(SeenString text, SeenString delimiter) {
    SeenArray result = split(text, delimiter);
    SeenArray* heap = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!heap) seen_oom_abort("String_split result", sizeof(SeenArray));
    *heap = result;
    return heap;
}

int64_t Vec_tryToArray_float(void* vecPtr) {
    return Vec_tryToArray_layout(vecPtr, 8, 0);
}

// ============================================================================
// BTreeMap with String keys
// BTreeMap_str uses strcmp for key comparison (SeenString keys, i64 values)
// ============================================================================

typedef struct {
    SeenString key;
    int64_t value;
} BTreeEntryStr;

typedef struct {
    BTreeEntryStr* entries;
    int64_t capacity;
    int64_t length;
    void (*drop_key)(int64_t);
    void (*drop_value)(int64_t);
} SeenBTreeMapStr;

static int64_t BTreeMap_find_str(BTreeEntryStr* entries, int64_t length,
    SeenString key, bool* found) {
    int64_t low = 0;
    int64_t high = length;
    while (low < high) {
        int64_t mid = low + (high - low) / 2;
        int cmp = BTreeMap_compare_string(entries[mid].key, key);
        if (cmp < 0) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    *found = low < length && BTreeMap_compare_string(entries[low].key, key) == 0;
    return low;
}

void BTreeMap_free_str(void* mapPtr) {
    BTreeMap_clear_str(mapPtr);
    BTreeMap_destroy(mapPtr, (int64_t)sizeof(BTreeEntryStr));
}

void* BTreeMap_new_str(void) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)seen_container_try_alloc(NULL, sizeof(SeenBTreeMapStr));
    if (!map) seen_oom_abort("BTreeMap_new_str header", sizeof(SeenBTreeMapStr));
    map->capacity = 16;
    map->entries = (BTreeEntryStr*)BTreeMap_alloc_entries(map,
        map->capacity, (int64_t)sizeof(BTreeEntryStr), "BTreeMap_new_str entries");
    map->length = 0;
    map->drop_key = NULL;
    map->drop_value = NULL;
    return map;
}

bool BTreeMap_insert_str(void* mapPtr, SeenString key, int64_t value) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str(map->entries, map->length, key, &found);
    if (found) {
        int64_t kept = value;
        int64_t previous = map->entries[index].value;
        map->entries[index].value = kept;
        if (map->drop_value) map->drop_value(previous);
        return false;
    }
    if (map->length >= map->capacity) {
        int64_t capacity = BTreeMap_next_capacity(map->capacity, "BTreeMap_insert grow");
        BTreeEntryStr* entries = (BTreeEntryStr*)BTreeMap_grow_entries(map,
            map->entries, map->capacity, capacity, sizeof(BTreeEntryStr), "BTreeMap_insert entries");
        map->entries = entries;
        map->capacity = capacity;
    }
    SeenString kept_key = BTreeMap_keep_string(map, key);
    int64_t kept_value = value;
    if (index < map->length) {
        memmove(&map->entries[index + 1], &map->entries[index],
            (size_t)(map->length - index) * sizeof(BTreeEntryStr));
    }
    map->entries[index].key = kept_key;
    map->entries[index].value = kept_value;
    map->length++;
    return true;
}

int64_t BTreeMap_get_str(void* mapPtr, SeenString key) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str(map->entries, map->length, key, &found);
    if (found) {
        return BTreeMap_make_some(map->entries[index].value);
    }
    return BTreeMap_make_none();
}

int64_t BTreeMap_getOrDefault_str(void* mapPtr, SeenString key, int64_t defaultValue) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str(map->entries, map->length, key, &found);
    if (found) {
        return map->entries[index].value;
    }
    return defaultValue;
}

int64_t BTreeMap_getUnchecked_str(void* mapPtr, SeenString key) {
    return BTreeMap_getOrDefault_str(mapPtr, key, 0);
}

bool BTreeMap_containsKey_str(void* mapPtr, SeenString key) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    bool found = false;
    BTreeMap_find_str(map->entries, map->length, key, &found);
    return found;
}

SeenArray* BTreeMap_keys_str(void* mapPtr) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_str(array, map->entries[i].key);
    }
    return array;
}

SeenArray* BTreeMap_values_str(void* mapPtr) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_i64(array, map->entries[i].value);
    }
    return array;
}

int64_t BTreeMap_size_str(void* mapPtr) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    return map->length;
}

int64_t BTreeMap_remove_str(void* mapPtr, SeenString key) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str(map->entries, map->length, key, &found);
    if (found) {
        SeenString stored_key = map->entries[index].key;
        int64_t value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeEntryStr));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeEntryStr));
        BTreeMap_release_string(stored_key);
        return BTreeMap_make_some(value);
    }
    return BTreeMap_make_none();
}

int64_t BTreeMap_removeOrDefault_str(void* mapPtr, SeenString key, int64_t defaultValue) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str(map->entries, map->length, key, &found);
    if (found) {
        SeenString stored_key = map->entries[index].key;
        int64_t value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeEntryStr));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeEntryStr));
        BTreeMap_release_string(stored_key);
        if (defaultValue && map->drop_value) map->drop_value(defaultValue);
        return value;
    }
    return defaultValue;
}

int64_t BTreeMap_removeUnchecked_str(void* mapPtr, SeenString key) {
    return BTreeMap_removeOrDefault_str(mapPtr, key, 0);
}

void BTreeMap_clear_str(void* mapPtr) {
    SeenBTreeMapStr* map = (SeenBTreeMapStr*)mapPtr;
    if (!map) return;
    int64_t length = map->length;
    map->length = 0;
    for (int64_t i = 0; i < length; i++) {
        SeenString key = map->entries[i].key;
        int64_t value = map->entries[i].value;
        memset(&map->entries[i], 0, sizeof(BTreeEntryStr));
        BTreeMap_release_string(key);
        if (map->drop_value) map->drop_value(value);
    }
}

// ============================================================================
// BTreeMap with String keys AND String values
// BTreeMap_str_str for BTreeMap<String, String> (used by VDOM)
// ============================================================================

typedef struct {
    SeenString key;
    SeenString value;
} BTreeEntryStrStr;

typedef struct {
    BTreeEntryStrStr* entries;
    int64_t capacity;
    int64_t length;
    void (*drop_key)(int64_t);
    void (*drop_value)(int64_t);
} SeenBTreeMapStrStr;

static int64_t BTreeMap_find_str_str(BTreeEntryStrStr* entries, int64_t length,
    SeenString key, bool* found) {
    int64_t low = 0;
    int64_t high = length;
    while (low < high) {
        int64_t mid = low + (high - low) / 2;
        int cmp = BTreeMap_compare_string(entries[mid].key, key);
        if (cmp < 0) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    *found = low < length && BTreeMap_compare_string(entries[low].key, key) == 0;
    return low;
}

void BTreeMap_free_str_str(void* mapPtr) {
    BTreeMap_clear_str_str(mapPtr);
    BTreeMap_destroy(mapPtr, (int64_t)sizeof(BTreeEntryStrStr));
}

void* BTreeMap_new_str_str(void) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)seen_container_try_alloc(NULL, sizeof(SeenBTreeMapStrStr));
    if (!map) seen_oom_abort("BTreeMap_new_str_str header", sizeof(SeenBTreeMapStrStr));
    map->capacity = 16;
    map->entries = (BTreeEntryStrStr*)BTreeMap_alloc_entries(map,
        map->capacity, (int64_t)sizeof(BTreeEntryStrStr), "BTreeMap_new_str_str entries");
    map->length = 0;
    map->drop_key = NULL;
    map->drop_value = NULL;
    return map;
}

bool BTreeMap_insert_str_str(void* mapPtr, SeenString key, SeenString value) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str_str(map->entries, map->length, key, &found);
    if (found) {
        SeenString kept = BTreeMap_keep_string(map, value);
        SeenString previous = map->entries[index].value;
        map->entries[index].value = kept;
        BTreeMap_release_string(previous);
        return false;
    }
    if (map->length >= map->capacity) {
        int64_t capacity = BTreeMap_next_capacity(map->capacity, "BTreeMap_insert grow");
        BTreeEntryStrStr* entries = (BTreeEntryStrStr*)BTreeMap_grow_entries(map,
            map->entries, map->capacity, capacity, sizeof(BTreeEntryStrStr), "BTreeMap_insert entries");
        map->entries = entries;
        map->capacity = capacity;
    }
    SeenString kept_key = BTreeMap_keep_string(map, key);
    SeenString kept_value = BTreeMap_keep_string(map, value);
    if (index < map->length) {
        memmove(&map->entries[index + 1], &map->entries[index],
            (size_t)(map->length - index) * sizeof(BTreeEntryStrStr));
    }
    map->entries[index].key = kept_key;
    map->entries[index].value = kept_value;
    map->length++;
    return true;
}

// Helper: create Option<String> as Some(value)
static int64_t BTreeMap_make_some_str(SeenString value) {
    // Option<String> layout: { i1 hasValue (8 bytes with padding), SeenString value (16 bytes) } = 24 bytes
    uint8_t* opt = (uint8_t*)seen_pool_alloc(24);  /* compiler Option heap ABI */
    *opt = 1;  // hasValue = true
    *(SeenString*)(opt + 8) = value;  // Store SeenString at offset 8
    return (int64_t)opt;
}

static int64_t BTreeMap_make_none_str(void) {
    uint8_t* opt = (uint8_t*)seen_pool_alloc(24);  /* compiler Option heap ABI */
    *opt = 0;  // hasValue = false
    // Leave value uninitialized (will be checked via hasValue before access)
    return (int64_t)opt;
}

// Returns Option<String> as i64 (pointer to { i1, SeenString })
int64_t BTreeMap_get_str_str(void* mapPtr, SeenString key) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str_str(map->entries, map->length, key, &found);
    if (found) {
        return BTreeMap_make_some_str(map->entries[index].value);
    }
    return BTreeMap_make_none_str();
}

SeenString BTreeMap_getOrDefault_str_str(void* mapPtr, SeenString key, SeenString defaultValue) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str_str(map->entries, map->length, key, &found);
    if (found) {
        return map->entries[index].value;
    }
    return defaultValue;
}

SeenString BTreeMap_getUnchecked_str_str(void* mapPtr, SeenString key) {
    SeenString empty = { 0, "" };
    return BTreeMap_getOrDefault_str_str(mapPtr, key, empty);
}

bool BTreeMap_containsKey_str_str(void* mapPtr, SeenString key) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    bool found = false;
    BTreeMap_find_str_str(map->entries, map->length, key, &found);
    return found;
}

SeenArray* BTreeMap_keys_str_str(void* mapPtr) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_str(array, map->entries[i].key);
    }
    return array;
}

SeenArray* BTreeMap_values_str_str(void* mapPtr) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_str(array, map->entries[i].value);
    }
    return array;
}

int64_t BTreeMap_size_str_str(void* mapPtr) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    return map->length;
}

// Returns Option<String> as i64 (pointer to { i1, SeenString })
int64_t BTreeMap_remove_str_str(void* mapPtr, SeenString key) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str_str(map->entries, map->length, key, &found);
    if (found) {
        SeenString stored_key = map->entries[index].key;
        SeenString value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeEntryStrStr));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeEntryStrStr));
        BTreeMap_release_string(stored_key);
        return BTreeMap_make_some_str(value);
    }
    return BTreeMap_make_none_str();
}

SeenString BTreeMap_removeOrDefault_str_str(void* mapPtr, SeenString key, SeenString defaultValue) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_str_str(map->entries, map->length, key, &found);
    if (found) {
        SeenString stored_key = map->entries[index].key;
        SeenString value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeEntryStrStr));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeEntryStrStr));
        BTreeMap_release_string(stored_key);
        return value;
    }
    return seen_string_rc_active() ? seen_str_take(defaultValue) : defaultValue;
}

SeenString BTreeMap_removeUnchecked_str_str(void* mapPtr, SeenString key) {
    SeenString empty = { 0, "" };
    return BTreeMap_removeOrDefault_str_str(mapPtr, key, empty);
}

void BTreeMap_clear_str_str(void* mapPtr) {
    SeenBTreeMapStrStr* map = (SeenBTreeMapStrStr*)mapPtr;
    if (!map) return;
    int64_t length = map->length;
    map->length = 0;
    for (int64_t i = 0; i < length; i++) {
        SeenString key = map->entries[i].key;
        SeenString value = map->entries[i].value;
        memset(&map->entries[i], 0, sizeof(BTreeEntryStrStr));
        BTreeMap_release_string(key);
        BTreeMap_release_string(value);
    }
}

// ============================================================================
// BTreeMap<Int, String> Runtime
// ============================================================================

typedef struct {
    int64_t key;
    SeenString value;
} BTreeEntryIntStr;

typedef struct {
    BTreeEntryIntStr* entries;
    int64_t capacity;
    int64_t length;
    void (*drop_key)(int64_t);
    void (*drop_value)(int64_t);
} SeenBTreeMapIntStr;

static int64_t BTreeMap_find_int_str(BTreeEntryIntStr* entries, int64_t length,
    int64_t key, bool* found) {
    int64_t low = 0;
    int64_t high = length;
    while (low < high) {
        int64_t mid = low + (high - low) / 2;
        if (entries[mid].key < key) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    *found = low < length && entries[low].key == key;
    return low;
}

void BTreeMap_free_int_str(void* mapPtr) {
    BTreeMap_clear_int_str(mapPtr);
    BTreeMap_destroy(mapPtr, (int64_t)sizeof(BTreeEntryIntStr));
}

void* BTreeMap_new_int_str(void) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)seen_container_try_alloc(NULL, sizeof(SeenBTreeMapIntStr));
    if (!map) seen_oom_abort("BTreeMap_new_int_str header", sizeof(SeenBTreeMapIntStr));
    map->capacity = 16;
    map->entries = (BTreeEntryIntStr*)BTreeMap_alloc_entries(map,
        map->capacity, (int64_t)sizeof(BTreeEntryIntStr), "BTreeMap_new_int_str entries");
    map->length = 0;
    map->drop_key = NULL;
    map->drop_value = NULL;
    return map;
}

bool BTreeMap_insert_int_str(void* mapPtr, int64_t key, SeenString value) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_int_str(map->entries, map->length, key, &found);
    if (found) {
        SeenString kept = BTreeMap_keep_string(map, value);
        SeenString previous = map->entries[index].value;
        map->entries[index].value = kept;
        BTreeMap_release_string(previous);
        if (map->drop_key) map->drop_key(key);
        return false;
    }
    if (map->length >= map->capacity) {
        int64_t capacity = BTreeMap_next_capacity(map->capacity, "BTreeMap_insert grow");
        BTreeEntryIntStr* entries = (BTreeEntryIntStr*)BTreeMap_grow_entries(map,
            map->entries, map->capacity, capacity, sizeof(BTreeEntryIntStr), "BTreeMap_insert entries");
        map->entries = entries;
        map->capacity = capacity;
    }
    int64_t kept_key = key;
    SeenString kept_value = BTreeMap_keep_string(map, value);
    if (index < map->length) {
        memmove(&map->entries[index + 1], &map->entries[index],
            (size_t)(map->length - index) * sizeof(BTreeEntryIntStr));
    }
    map->entries[index].key = kept_key;
    map->entries[index].value = kept_value;
    map->length++;
    return true;
}

int64_t BTreeMap_get_int_str(void* mapPtr, int64_t key) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_int_str(map->entries, map->length, key, &found);
    if (found) {
        return BTreeMap_make_some_str(map->entries[index].value);
    }
    return BTreeMap_make_none_str();
}

SeenString BTreeMap_getOrDefault_int_str(void* mapPtr, int64_t key, SeenString defaultValue) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_int_str(map->entries, map->length, key, &found);
    if (found) {
        return map->entries[index].value;
    }
    return defaultValue;
}

SeenString BTreeMap_getUnchecked_int_str(void* mapPtr, int64_t key) {
    SeenString empty = { 0, "" };
    return BTreeMap_getOrDefault_int_str(mapPtr, key, empty);
}

bool BTreeMap_containsKey_int_str(void* mapPtr, int64_t key) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    bool found = false;
    BTreeMap_find_int_str(map->entries, map->length, key, &found);
    return found;
}

SeenArray* BTreeMap_keys_int_str(void* mapPtr) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_i64(array, map->entries[i].key);
    }
    return array;
}

SeenArray* BTreeMap_values_int_str(void* mapPtr) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->length; i++) {
        seen_arr_push_str(array, map->entries[i].value);
    }
    return array;
}

int64_t BTreeMap_size_int_str(void* mapPtr) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    return map->length;
}

int64_t BTreeMap_remove_int_str(void* mapPtr, int64_t key) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_int_str(map->entries, map->length, key, &found);
    if (found) {
        int64_t stored_key = map->entries[index].key;
        SeenString value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeEntryIntStr));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeEntryIntStr));
        if (map->drop_key) map->drop_key(stored_key);
        return BTreeMap_make_some_str(value);
    }
    return BTreeMap_make_none_str();
}

SeenString BTreeMap_removeOrDefault_int_str(void* mapPtr, int64_t key, SeenString defaultValue) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    bool found = false;
    int64_t index = BTreeMap_find_int_str(map->entries, map->length, key, &found);
    if (found) {
        int64_t stored_key = map->entries[index].key;
        SeenString value = map->entries[index].value;
        if (index < map->length - 1) {
            memmove(&map->entries[index], &map->entries[index + 1],
                (size_t)(map->length - index - 1) * sizeof(BTreeEntryIntStr));
        }
        map->length--;
        memset(&map->entries[map->length], 0, sizeof(BTreeEntryIntStr));
        if (map->drop_key) map->drop_key(stored_key);
        return value;
    }
    return seen_string_rc_active() ? seen_str_take(defaultValue) : defaultValue;
}

SeenString BTreeMap_removeUnchecked_int_str(void* mapPtr, int64_t key) {
    SeenString empty = { 0, "" };
    return BTreeMap_removeOrDefault_int_str(mapPtr, key, empty);
}

void BTreeMap_clear_int_str(void* mapPtr) {
    SeenBTreeMapIntStr* map = (SeenBTreeMapIntStr*)mapPtr;
    if (!map) return;
    int64_t length = map->length;
    map->length = 0;
    for (int64_t i = 0; i < length; i++) {
        int64_t key = map->entries[i].key;
        SeenString value = map->entries[i].value;
        memset(&map->entries[i], 0, sizeof(BTreeEntryIntStr));
        if (map->drop_key) map->drop_key(key);
        BTreeMap_release_string(value);
    }
}

/* Source-visible ordered-map helpers share the runtime's binary-search and
 * native payload authority. Entry class allocation and destruction remain
 * typed compiler operations: narrow scalar fields need explicit conversion
 * to these native words, and inferred Link storage must keep its own route. */
static int64_t seen_btree_native_order_i64(int64_t left, int64_t right) {
    return left < right ? 0 : (left == right ? 1 : 2);
}
static int64_t seen_btree_native_order_str(SeenString left, SeenString right) {
    int comparison = BTreeMap_compare_string(left, right);
    return comparison < 0 ? 0 : (comparison == 0 ? 1 : 2);
}
int64_t seen_btree_native_insertionIndex(void* map, int64_t found_index) {
    (void)map;
    /* -(INT64_MIN + 1) is representable; do not negate INT64_MIN. */
    return found_index >= 0 ? found_index : -(found_index + 1);
}
#define SEEN_BTREE_SOURCE_HELPERS(SUFFIX, MAP, ENTRY, KEY, VALUE, FIND, ORDER) \
int64_t seen_btree_native_findIndex##SUFFIX(void* pointer, KEY key) {                       \
    MAP* map = pointer;                                                                    \
    if (!map || map->length < 0 || map->length > map->capacity)                            \
        seen_link_fatal("invalid native BTreeMap header");                                \
    bool found = false;                                                                   \
    int64_t index = FIND(map->entries, map->length, key, &found);                           \
    return found ? index : -index - 1;                                                     \
}                                                                                        \
int64_t seen_btree_native_compareKeys##SUFFIX(void* pointer, KEY left, KEY right) {         \
    (void)pointer;                                                                         \
    return ORDER(left, right);                                                             \
}                                                                                        \
void seen_btree_native_insertEntryAt##SUFFIX(void* pointer, int64_t index,                  \
    KEY key, VALUE value) {                                                               \
    MAP* map = pointer;                                                                    \
    if (!map || map->length < 0 || map->length > map->capacity ||                          \
        index < 0 || index > map->length)                                                 \
        seen_link_fatal("invalid native BTreeMap insertion");                             \
    bool found = false;                                                                   \
    int64_t actual = FIND(map->entries, map->length, key, &found);                          \
    if (found || actual != index)                                                         \
        seen_link_fatal("BTreeMap entry position violates sorted unique keys");            \
    /* Words transfer one owner; String insertion acquires its stored count. */            \
    if (!BTreeMap_insert##SUFFIX(map, key, value))                                         \
        seen_link_fatal("BTreeMap insertion unexpectedly replaced an entry");              \
}                                                                                        \
void seen_btree_native_removeEntryAt##SUFFIX(void* pointer, int64_t index,                  \
    void* output) {                                                                       \
    MAP* map = pointer;                                                                    \
    if (!map || !output || map->length < 0 || map->length > map->capacity ||                \
        index < 0 || index >= map->length)                                                \
        seen_link_fatal("invalid native BTreeMap removal");                                \
    /* Transfer both actual payloads without invoking either owning callback. */           \
    memcpy(output, &map->entries[index], sizeof(ENTRY));                                   \
    if (index < map->length - 1)                                                          \
        memmove(&map->entries[index], &map->entries[index + 1],                            \
            (size_t)(map->length - index - 1) * sizeof(ENTRY));                            \
    --map->length;                                                                        \
    memset(&map->entries[map->length], 0, sizeof(ENTRY));                                   \
}
SEEN_BTREE_SOURCE_HELPERS(, SeenBTreeMap, BTreeMapEntry, int64_t, int64_t,
    BTreeMap_find_i64, seen_btree_native_order_i64)
SEEN_BTREE_SOURCE_HELPERS(_str, SeenBTreeMapStr, BTreeEntryStr, SeenString, int64_t,
    BTreeMap_find_str, seen_btree_native_order_str)
SEEN_BTREE_SOURCE_HELPERS(_str_str, SeenBTreeMapStrStr, BTreeEntryStrStr, SeenString, SeenString,
    BTreeMap_find_str_str, seen_btree_native_order_str)
SEEN_BTREE_SOURCE_HELPERS(_int_str, SeenBTreeMapIntStr, BTreeEntryIntStr, int64_t, SeenString,
    BTreeMap_find_int_str, seen_btree_native_order_i64)
#undef SEEN_BTREE_SOURCE_HELPERS

// ============================================================================
// Store Framework Runtime (for @store decorator)
// ============================================================================

#define SEEN_MAX_MUTATIONS 65536
#define SEEN_MAX_SNAPSHOTS 1024

// Mutation entry for replay
typedef struct {
    int64_t frame_id;
    int64_t timestamp;
    char method_name[64];
    char field_name[64];
} SeenMutationEntry;

// Snapshot entry
typedef struct {
    int64_t frame_id;
    int64_t timestamp;
    int mutation_index;
} SeenSnapshotEntry;

// Global store registry
static SeenMutationEntry g_mutations[SEEN_MAX_MUTATIONS];
static int g_mutation_count = 0;
static SeenSnapshotEntry g_snapshots[SEEN_MAX_SNAPSHOTS];
static int g_snapshot_count = 0;
static int64_t g_store_frame = 0;
static int64_t g_store_timestamp = 0;
static int g_store_initialized = 0;

static void __seen_store_init(void) {
    if (g_store_initialized) return;
    g_store_initialized = 1;
    g_mutation_count = 0;
    g_snapshot_count = 0;
    g_store_frame = 0;
    g_store_timestamp = 0;
}

// Log a mutation
void __seen_store_log_mutation(SeenString method_name, SeenString field_name) {
    __seen_store_init();

    if (g_mutation_count >= SEEN_MAX_MUTATIONS) {
        fprintf(stderr, "WARNING: Store mutation log full (max %d)\n", SEEN_MAX_MUTATIONS);
        return;
    }

    SeenMutationEntry* entry = &g_mutations[g_mutation_count++];
    entry->frame_id = g_store_frame;
    entry->timestamp = g_store_timestamp++;

    // Copy method name
    if (seen_str_ptr(&method_name) && seen_str_len(method_name) > 0) {
        int copy_len = (seen_str_len(method_name) < 63) ? seen_str_len(method_name) : 63;
        memcpy(entry->method_name, seen_str_ptr(&method_name), copy_len);
        entry->method_name[copy_len] = '\0';
    } else {
        entry->method_name[0] = '\0';
    }

    // Copy field name
    if (seen_str_ptr(&field_name) && seen_str_len(field_name) > 0) {
        int copy_len = (seen_str_len(field_name) < 63) ? seen_str_len(field_name) : 63;
        memcpy(entry->field_name, seen_str_ptr(&field_name), copy_len);
        entry->field_name[copy_len] = '\0';
    } else {
        entry->field_name[0] = '\0';
    }
}

// Take a snapshot
void __seen_store_take_snapshot(void) {
    __seen_store_init();

    if (g_snapshot_count >= SEEN_MAX_SNAPSHOTS) {
        fprintf(stderr, "WARNING: Store snapshot log full (max %d)\n", SEEN_MAX_SNAPSHOTS);
        return;
    }

    SeenSnapshotEntry* entry = &g_snapshots[g_snapshot_count++];
    entry->frame_id = g_store_frame;
    entry->timestamp = g_store_timestamp;
    entry->mutation_index = g_mutation_count;
}

// Get mutation count
int64_t __seen_store_get_mutation_count(void) {
    return g_mutation_count;
}

// Set current frame
void __seen_store_set_frame(int64_t frame) {
    __seen_store_init();
    g_store_frame = frame;
}

// ============================================================================
// Middleware Framework Runtime (for @middleware_stack decorator)
// ============================================================================

static int64_t g_middleware_invocation_count = 0;

// Increment middleware invocation counter
void __seen_middleware_increment_count(void) {
    g_middleware_invocation_count++;
}

// Get middleware invocation count
int64_t __seen_middleware_get_count(void) {
    return g_middleware_invocation_count;
}

// ============================================================================
// CPU Feature Detection (for SIMD multi-versioned codegen)
// ============================================================================

typedef struct {
    int sse2;
    int sse3;
    int ssse3;
    int sse41;
    int sse42;
    int avx;
    int avx2;
    int fma;
    int bmi1;
    int bmi2;
    int avx512f;
    int avx512bw;
    int avx512dq;
    int avx512vl;
    int avx512vnni;
    int avx512bf16;
    int neon;
    int sve;
    int riscv64;
    int rvv;
    int apx;
    int avx10;
    int detected;
} SeenCPUFeatures;

static SeenCPUFeatures g_cpu_features = {0};

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <cpuid.h>

static void seen_cpu_normalize_x86_state(uint64_t xcr0) {
    /* Normalize instruction availability against the OS ABI register state.
       Selection, permitted fallback and kernel policy remain in Seen. */
    if ((xcr0 & 6u) != 6u || !g_cpu_features.avx) {
        g_cpu_features.avx = 0; g_cpu_features.avx2 = 0; g_cpu_features.fma = 0;
    }
    if ((xcr0 & 230u) != 230u || !g_cpu_features.avx || !g_cpu_features.avx512f) {
        g_cpu_features.avx512f = 0; g_cpu_features.avx512bw = 0;
        g_cpu_features.avx512dq = 0; g_cpu_features.avx512vl = 0;
        g_cpu_features.avx512vnni = 0; g_cpu_features.avx512bf16 = 0;
    }
}

static void seen_cpu_detect_impl(void) {
    if (g_cpu_features.detected) return;
    g_cpu_features.detected = 1;

    unsigned int eax, ebx, ecx, edx;
    uint64_t xcr0 = 0;

    // Basic features (leaf 1)
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
        g_cpu_features.sse2  = (edx >> 26) & 1;
        g_cpu_features.sse3  = (ecx >> 0)  & 1;
        g_cpu_features.ssse3 = (ecx >> 9)  & 1;
        g_cpu_features.sse41 = (ecx >> 19) & 1;
        g_cpu_features.sse42 = (ecx >> 20) & 1;
        g_cpu_features.avx   = (ecx >> 28) & 1;
        g_cpu_features.fma   = (ecx >> 12) & 1;
        /* XGETBV is legal only when hardware and OS both enabled XSAVE. */
        if ((ecx & ((1u << 26) | (1u << 27))) == ((1u << 26) | (1u << 27))) {
            uint32_t low, high;
            __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
            xcr0 = ((uint64_t)high << 32) | low;
        }
    }

    // Extended features (leaf 7, subleaf 0)
    if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) {
        g_cpu_features.avx2     = (ebx >> 5)  & 1;
        g_cpu_features.bmi1     = (ebx >> 3)  & 1;
        g_cpu_features.bmi2     = (ebx >> 8)  & 1;
        g_cpu_features.avx512f  = (ebx >> 16) & 1;
        g_cpu_features.avx512bw = (ebx >> 30) & 1;
        g_cpu_features.avx512dq = (ebx >> 17) & 1;
        g_cpu_features.avx512vl = (ebx >> 31) & 1;
        g_cpu_features.avx512vnni = (ecx >> 11) & 1;
    }

    // Extended features (leaf 7, subleaf 1) — APX and AVX10
    if (__get_cpuid_count(7, 1, &eax, &ebx, &ecx, &edx)) {
        g_cpu_features.avx10 = (edx >> 19) & 1;
        g_cpu_features.apx   = (edx >> 21) & 1;
        g_cpu_features.avx512bf16 = (eax >> 5) & 1;
    }
    seen_cpu_normalize_x86_state(xcr0);
}

#elif defined(__aarch64__)

#if defined(__linux__)
#include <sys/auxv.h>
#include <asm/hwcap.h>
static void seen_cpu_detect_impl(void) {
    if (g_cpu_features.detected) return;
    g_cpu_features.detected = 1;

    unsigned long hwcap = getauxval(AT_HWCAP);
    g_cpu_features.neon = (hwcap & HWCAP_ASIMD) ? 1 : 0; // OS-advertised register state
    g_cpu_features.sve  = (hwcap & HWCAP_SVE) ? 1 : 0;
}
#elif defined(__APPLE__)
static void seen_cpu_detect_impl(void) {
    if (g_cpu_features.detected) return;
    g_cpu_features.detected = 1;
    g_cpu_features.neon = 1;  // Always available on Apple Silicon
    g_cpu_features.sve = 0;   // Apple Silicon does not support SVE
}
#else
static void seen_cpu_detect_impl(void) {
    if (g_cpu_features.detected) return;
    g_cpu_features.detected = 1;
    g_cpu_features.neon = 0;  // Unknown OS ABI must not grant vector state
}
#endif

#elif defined(__riscv) && (__riscv_xlen == 64)

static void seen_cpu_detect_impl(void) {
    if (g_cpu_features.detected) return;
    g_cpu_features.detected = 1;
    g_cpu_features.riscv64 = 1;
    g_cpu_features.rvv = 0; // RVV codegen/runtime support is not enabled yet.
}

#else
// Fallback: no hardware detection
static void seen_cpu_detect_impl(void) {
    if (g_cpu_features.detected) return;
    g_cpu_features.detected = 1;
}
#endif

// Auto-detect at program startup
__attribute__((constructor))
static void seen_cpu_auto_detect(void) {
    seen_cpu_detect_impl();
}

void seen_cpu_detect(void) {
    seen_cpu_detect_impl();
}

int64_t seen_cpu_has_feature(SeenString name) {
    seen_cpu_detect_impl();
    if (seen_str_len(name) == 0 || !seen_str_ptr(&name)) return 0;

    // Match feature names
    if (seen_str_len(name) == 4 && memcmp(seen_str_ptr(&name), "sse2", 4) == 0) return g_cpu_features.sse2;
    if (seen_str_len(name) == 4 && memcmp(seen_str_ptr(&name), "sse3", 4) == 0) return g_cpu_features.sse3;
    if (seen_str_len(name) == 5 && memcmp(seen_str_ptr(&name), "ssse3", 5) == 0) return g_cpu_features.ssse3;
    if (seen_str_len(name) == 5 && memcmp(seen_str_ptr(&name), "sse41", 5) == 0) return g_cpu_features.sse41;
    if (seen_str_len(name) == 6 && memcmp(seen_str_ptr(&name), "sse4.1", 6) == 0) return g_cpu_features.sse41;
    if (seen_str_len(name) == 5 && memcmp(seen_str_ptr(&name), "sse42", 5) == 0) return g_cpu_features.sse42;
    if (seen_str_len(name) == 6 && memcmp(seen_str_ptr(&name), "sse4.2", 6) == 0) return g_cpu_features.sse42;
    if (seen_str_len(name) == 3 && memcmp(seen_str_ptr(&name), "avx", 3) == 0) return g_cpu_features.avx;
    if (seen_str_len(name) == 4 && memcmp(seen_str_ptr(&name), "avx2", 4) == 0) return g_cpu_features.avx2;
    if (seen_str_len(name) == 3 && memcmp(seen_str_ptr(&name), "fma", 3) == 0) return g_cpu_features.fma;
    if (seen_str_len(name) == 4 && memcmp(seen_str_ptr(&name), "bmi1", 4) == 0) return g_cpu_features.bmi1;
    if (seen_str_len(name) == 4 && memcmp(seen_str_ptr(&name), "bmi2", 4) == 0) return g_cpu_features.bmi2;
    if (seen_str_len(name) == 7 && memcmp(seen_str_ptr(&name), "avx512f", 7) == 0) return g_cpu_features.avx512f;
    if (seen_str_len(name) == 8 && memcmp(seen_str_ptr(&name), "avx512bw", 8) == 0) return g_cpu_features.avx512bw;
    if (seen_str_len(name) == 8 && memcmp(seen_str_ptr(&name), "avx512dq", 8) == 0) return g_cpu_features.avx512dq;
    if (seen_str_len(name) == 8 && memcmp(seen_str_ptr(&name), "avx512vl", 8) == 0) return g_cpu_features.avx512vl;
    if (seen_str_len(name) == 10 && memcmp(seen_str_ptr(&name), "avx512vnni", 10) == 0) return g_cpu_features.avx512vnni;
    if (seen_str_len(name) == 10 && memcmp(seen_str_ptr(&name), "avx512bf16", 10) == 0) return g_cpu_features.avx512bf16;
    if (seen_str_len(name) == 4 && memcmp(seen_str_ptr(&name), "neon", 4) == 0) return g_cpu_features.neon;
    if (seen_str_len(name) == 3 && memcmp(seen_str_ptr(&name), "sve", 3) == 0) return g_cpu_features.sve;
    if (seen_str_len(name) == 7 && memcmp(seen_str_ptr(&name), "riscv64", 7) == 0) return g_cpu_features.riscv64;
    if (seen_str_len(name) == 3 && memcmp(seen_str_ptr(&name), "rvv", 3) == 0) return g_cpu_features.rvv;
    if (seen_str_len(name) == 3 && memcmp(seen_str_ptr(&name), "apx", 3) == 0) return g_cpu_features.apx;
    if (seen_str_len(name) == 5 && memcmp(seen_str_ptr(&name), "avx10", 5) == 0) return g_cpu_features.avx10;

    return 0;
}

// Returns SIMD tier: 0=scalar, 1=SSE4.2, 2=AVX2, 3=AVX-512, 4=NEON, 5=SVE
int64_t seen_cpu_simd_tier(void) {
    seen_cpu_detect_impl();

#if defined(__aarch64__)
    if (g_cpu_features.sve) return 5;
    if (g_cpu_features.neon) return 4;
    return 0;
#else
    if (g_cpu_features.avx512f && g_cpu_features.avx512bw &&
        g_cpu_features.avx512dq && g_cpu_features.avx512vl && g_cpu_features.fma) return 3;
    if (g_cpu_features.avx2 && g_cpu_features.fma) return 2;
    if (g_cpu_features.sse42) return 1;
    return 0;
#endif
}

// ============================================================================
// 32-bit Index Arena Allocator
// ============================================================================

typedef struct SeenArena {
    char* base;
    uint32_t offset;
    uint32_t capacity;
} SeenArena;

void* seen_arena_new(int64_t capacity) {
    if (capacity <= 0 || capacity > UINT32_MAX) return NULL;
    SeenArena* arena = (SeenArena*)seen_try_malloc(sizeof(SeenArena));
    if (!arena) return NULL;
    arena->base = (char*)seen_try_malloc(capacity);
    if (!arena->base) {
        free(arena);
        seen_memory_release_reservation(sizeof(SeenArena));
        return NULL;
    }
    arena->offset = 0;
    arena->capacity = (uint32_t)capacity;
    return (void*)arena;
}

// Returns 32-bit index into arena, or 0xFFFFFFFF on failure
int64_t seen_arena_alloc(void* arenaPtr, int64_t size) {
    SeenArena* arena = (SeenArena*)arenaPtr;
    if (!arena || size <= 0) return (int64_t)0xFFFFFFFF;

    // Align to 8 bytes
    uint32_t aligned = (uint32_t)((size + 7) & ~7);
    if (arena->offset + aligned > arena->capacity) return (int64_t)0xFFFFFFFF;

    uint32_t idx = arena->offset;
    arena->offset += aligned;
    return (int64_t)idx;
}

// Convert 32-bit index to pointer
void* seen_arena_get(void* arenaPtr, int64_t index) {
    SeenArena* arena = (SeenArena*)arenaPtr;
    if (!arena || index < 0 || (uint32_t)index >= arena->offset) return NULL;
    return arena->base + (uint32_t)index;
}

void seen_arena_reset(void* arenaPtr) {
    SeenArena* arena = (SeenArena*)arenaPtr;
    if (arena) arena->offset = 0;
}

void seen_arena_free(void* arenaPtr) {
    SeenArena* arena = (SeenArena*)arenaPtr;
    if (!arena) return;
    seen_memory_release_reservation(arena->capacity);
    free(arena->base);
    seen_memory_release_reservation(sizeof(SeenArena));
    free(arena);
}

int64_t seen_arena_used(void* arenaPtr) {
    SeenArena* arena = (SeenArena*)arenaPtr;
    return arena ? (int64_t)arena->offset : 0;
}

int64_t seen_arena_remaining(void* arenaPtr) {
    SeenArena* arena = (SeenArena*)arenaPtr;
    return arena ? (int64_t)(arena->capacity - arena->offset) : 0;
}

// ============================================================================
// Cache-Oblivious Layout Probes
// ============================================================================

#define SEEN_PROBE_SAMPLE_RATE 64
#define SEEN_PROBE_CACHE_LINE 64

typedef struct SeenLayoutProbe {
    const char* tag;
    uint64_t access_count;
    uint64_t sampled_count;
    uint64_t sequential_count;  // stride-1 accesses
    uint64_t random_count;      // non-sequential accesses
    void* last_addr;
} SeenLayoutProbe;

void* seen_probe_new(SeenString tag) {
    SeenLayoutProbe* probe =
        (SeenLayoutProbe*)seen_try_calloc(1, sizeof(SeenLayoutProbe));
    if (!probe) return NULL;
    // Copy tag string
    char* tag_copy = seen_runtime_alloc_chars(seen_str_len(tag), "layout probe tag");
    memcpy(tag_copy, seen_str_ptr(&tag), seen_str_len(tag));
    tag_copy[seen_str_len(tag)] = '\0';
    probe->tag = tag_copy;
    return probe;
}

void seen_probe_access(void* probePtr, void* addr) {
    SeenLayoutProbe* probe = (SeenLayoutProbe*)probePtr;
    if (!probe) return;
    probe->access_count++;

    // Sample every Nth access to estimate cache behavior
    if ((probe->access_count & (SEEN_PROBE_SAMPLE_RATE - 1)) == 0) {
        probe->sampled_count++;
        if (probe->last_addr) {
            ptrdiff_t diff = (char*)addr - (char*)probe->last_addr;
            if (diff < 0) diff = -diff;
            if (diff <= SEEN_PROBE_CACHE_LINE) {
                probe->sequential_count++;
            } else {
                probe->random_count++;
            }
        }
        probe->last_addr = addr;
    }
}

void seen_probe_report(void* probePtr) {
    SeenLayoutProbe* probe = (SeenLayoutProbe*)probePtr;
    if (!probe) return;

    double seq_pct = 0.0;
    if (probe->sampled_count > 0) {
        seq_pct = (double)probe->sequential_count / (double)probe->sampled_count * 100.0;
    }
    fprintf(stderr, "[LayoutProbe '%s'] accesses=%lu sampled=%lu sequential=%.1f%% random=%.1f%%\n",
            probe->tag ? probe->tag : "?",
            (unsigned long)probe->access_count,
            (unsigned long)probe->sampled_count,
            seq_pct, 100.0 - seq_pct);
}

void seen_probe_free(void* probePtr) {
    SeenLayoutProbe* probe = (SeenLayoutProbe*)probePtr;
    if (!probe) return;
    if (probe->tag) {
        seen_memory_release_reservation((int64_t)strlen(probe->tag) + 1);
    }
    free((void*)probe->tag);
    seen_memory_release_reservation(sizeof(SeenLayoutProbe));
    free(probe);
}

// ============================================================================
// Perf Dashboard JSON Export
// ============================================================================

void seen_perf_export_json(SeenString path) {
    seen_cpu_detect_impl();

    FILE* f = fopen(seen_str_ptr(&path) ? seen_str_ptr(&path) : "seen_perf.json", "w");
    if (!f) return;

    fprintf(f, "{\n");

    // CPU features
    fprintf(f, "  \"cpu_features\": {\n");
    fprintf(f, "    \"sse2\": %d,\n", g_cpu_features.sse2);
    fprintf(f, "    \"sse3\": %d,\n", g_cpu_features.sse3);
    fprintf(f, "    \"ssse3\": %d,\n", g_cpu_features.ssse3);
    fprintf(f, "    \"sse4.1\": %d,\n", g_cpu_features.sse41);
    fprintf(f, "    \"sse4.2\": %d,\n", g_cpu_features.sse42);
    fprintf(f, "    \"avx\": %d,\n", g_cpu_features.avx);
    fprintf(f, "    \"avx2\": %d,\n", g_cpu_features.avx2);
    fprintf(f, "    \"fma\": %d,\n", g_cpu_features.fma);
    fprintf(f, "    \"bmi1\": %d,\n", g_cpu_features.bmi1);
    fprintf(f, "    \"bmi2\": %d,\n", g_cpu_features.bmi2);
    fprintf(f, "    \"avx512f\": %d,\n", g_cpu_features.avx512f);
    fprintf(f, "    \"avx512bw\": %d,\n", g_cpu_features.avx512bw);
    fprintf(f, "    \"avx512dq\": %d,\n", g_cpu_features.avx512dq);
    fprintf(f, "    \"avx512vl\": %d,\n", g_cpu_features.avx512vl);
    fprintf(f, "    \"neon\": %d,\n", g_cpu_features.neon);
    fprintf(f, "    \"sve\": %d,\n", g_cpu_features.sve);
    fprintf(f, "    \"riscv64\": %d,\n", g_cpu_features.riscv64);
    fprintf(f, "    \"rvv\": %d,\n", g_cpu_features.rvv);
    fprintf(f, "    \"apx\": %d,\n", g_cpu_features.apx);
    fprintf(f, "    \"avx10\": %d\n", g_cpu_features.avx10);
    fprintf(f, "  },\n");

    // SIMD tier
    fprintf(f, "  \"simd_tier\": %ld\n", (long)seen_cpu_simd_tier());

    fprintf(f, "}\n");
    fclose(f);
}

// ============================================================================
// SIMD Vector Runtime Functions
// ============================================================================

static void* seen_simd_alloc(int64_t size, int64_t alignment, const char* label) {
    void* ptr = seen_try_aligned_realloc(NULL, 0, size, alignment);
    if (!ptr) seen_oom_abort(label, size);
    return ptr;
}

static double* seen_simd_array_f64_data(SeenArray* arr, int64_t* len_io) {
    if (!len_io) return NULL;
    if (!arr || !arr->data || *len_io <= 0 || arr->len <= 0) {
        *len_io = 0;
        return NULL;
    }
    if (arr->element_size < (int64_t)sizeof(double)) {
        *len_io = 0;
        return NULL;
    }
    if (*len_io > arr->len) {
        *len_io = arr->len;
    }
    return (double*)arr->data;
}

static double seen_simd_reduce_sum_f64_scalar(double* data, int64_t len) {
    double sum = 0.0;
    for (int64_t i = 0; i < len; i++) sum += data[i];
    return sum;
}

static double seen_simd_dot_product_f64_scalar(double* a, double* b, int64_t len) {
    double sum = 0.0;
    for (int64_t i = 0; i < len; i++) sum += a[i] * b[i];
    return sum;
}

static double seen_simd_reduce_min_f64_scalar(double* data, int64_t len) {
    if (len <= 0) return 0.0;
    double min_val = data[0];
    for (int64_t i = 1; i < len; i++) if (data[i] < min_val) min_val = data[i];
    return min_val;
}

static double seen_simd_reduce_max_f64_scalar(double* data, int64_t len) {
    if (len <= 0) return 0.0;
    double max_val = data[0];
    for (int64_t i = 1; i < len; i++) if (data[i] > max_val) max_val = data[i];
    return max_val;
}

static void seen_simd_prefix_sum_f64_scalar(double* data, int64_t len) {
    for (int64_t i = 1; i < len; i++) data[i] += data[i - 1];
}

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>

// --- 4-wide float (SSE) ---
// SSE2 is baseline for x86_64, SSE3 needed for movehdup

__attribute__((target("sse2")))
void seen_simd_f4_splat_into(void* out, double val) {
    *(__m128*)out = _mm_set1_ps((float)val);
}

__attribute__((target("sse2")))
void seen_simd_f4_add_into(void* out, void* a, void* b) {
    *(__m128*)out = _mm_add_ps(*(__m128*)a, *(__m128*)b);
}

__attribute__((target("sse2")))
void seen_simd_f4_sub_into(void* out, void* a, void* b) {
    *(__m128*)out = _mm_sub_ps(*(__m128*)a, *(__m128*)b);
}

__attribute__((target("sse2")))
void seen_simd_f4_mul_into(void* out, void* a, void* b) {
    *(__m128*)out = _mm_mul_ps(*(__m128*)a, *(__m128*)b);
}

__attribute__((target("sse2")))
void seen_simd_f4_div_into(void* out, void* a, void* b) {
    *(__m128*)out = _mm_div_ps(*(__m128*)a, *(__m128*)b);
}

__attribute__((target("sse2")))
void seen_simd_f4_min_into(void* out, void* a, void* b) {
    *(__m128*)out = _mm_min_ps(*(__m128*)a, *(__m128*)b);
}

__attribute__((target("sse2")))
void seen_simd_f4_max_into(void* out, void* a, void* b) {
    *(__m128*)out = _mm_max_ps(*(__m128*)a, *(__m128*)b);
}

__attribute__((target("sse2")))
void seen_simd_f4_load_into(void* out, void* ptr) {
    *(__m128*)out = _mm_loadu_ps((float*)ptr);
}

__attribute__((target("sse2")))
void* seen_simd_f4_splat(double val) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_set1_ps((float)val);
    return r;
}

__attribute__((target("sse2")))
void* seen_simd_f4_add(void* a, void* b) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_add_ps(*(__m128*)a, *(__m128*)b);
    return r;
}

__attribute__((target("sse2")))
void* seen_simd_f4_sub(void* a, void* b) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_sub_ps(*(__m128*)a, *(__m128*)b);
    return r;
}

__attribute__((target("sse2")))
void* seen_simd_f4_mul(void* a, void* b) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_mul_ps(*(__m128*)a, *(__m128*)b);
    return r;
}

__attribute__((target("sse2")))
void* seen_simd_f4_div(void* a, void* b) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_div_ps(*(__m128*)a, *(__m128*)b);
    return r;
}

__attribute__((target("sse2")))
void* seen_simd_f4_min(void* a, void* b) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_min_ps(*(__m128*)a, *(__m128*)b);
    return r;
}

__attribute__((target("sse2")))
void* seen_simd_f4_max(void* a, void* b) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_max_ps(*(__m128*)a, *(__m128*)b);
    return r;
}

__attribute__((target("sse3")))
double seen_simd_f4_sum(void* a) {
    __m128 v = *(__m128*)a;
    __m128 shuf = _mm_movehdup_ps(v);
    __m128 sums = _mm_add_ps(v, shuf);
    shuf = _mm_movehl_ps(shuf, sums);
    sums = _mm_add_ss(sums, shuf);
    return (double)_mm_cvtss_f32(sums);
}

__attribute__((target("sse3")))
double seen_simd_f4_dot(void* a, void* b) {
    __m128 prod = _mm_mul_ps(*(__m128*)a, *(__m128*)b);
    __m128 shuf = _mm_movehdup_ps(prod);
    __m128 sums = _mm_add_ps(prod, shuf);
    shuf = _mm_movehl_ps(shuf, sums);
    sums = _mm_add_ss(sums, shuf);
    return (double)_mm_cvtss_f32(sums);
}

__attribute__((target("sse2")))
void* seen_simd_f4_load(void* ptr) {
    __m128* r = (__m128*)seen_simd_alloc((int64_t)sizeof(__m128), 16, "SIMD f4");
    *r = _mm_loadu_ps((float*)ptr);
    return r;
}

__attribute__((target("sse2")))
void seen_simd_f4_store(void* vec, void* ptr) {
    _mm_storeu_ps((float*)ptr, *(__m128*)vec);
}

// --- 8-wide float (AVX2) ---

__attribute__((target("avx2")))
void seen_simd_f8_splat_into(void* out, double val) {
    *(__m256*)out = _mm256_set1_ps((float)val);
}

__attribute__((target("avx2")))
void seen_simd_f8_add_into(void* out, void* a, void* b) {
    *(__m256*)out = _mm256_add_ps(*(__m256*)a, *(__m256*)b);
}

__attribute__((target("avx2")))
void seen_simd_f8_sub_into(void* out, void* a, void* b) {
    *(__m256*)out = _mm256_sub_ps(*(__m256*)a, *(__m256*)b);
}

__attribute__((target("avx2")))
void seen_simd_f8_mul_into(void* out, void* a, void* b) {
    *(__m256*)out = _mm256_mul_ps(*(__m256*)a, *(__m256*)b);
}

__attribute__((target("avx2")))
void seen_simd_f8_div_into(void* out, void* a, void* b) {
    *(__m256*)out = _mm256_div_ps(*(__m256*)a, *(__m256*)b);
}

__attribute__((target("avx2")))
void seen_simd_f8_min_into(void* out, void* a, void* b) {
    *(__m256*)out = _mm256_min_ps(*(__m256*)a, *(__m256*)b);
}

__attribute__((target("avx2")))
void seen_simd_f8_max_into(void* out, void* a, void* b) {
    *(__m256*)out = _mm256_max_ps(*(__m256*)a, *(__m256*)b);
}

__attribute__((target("avx2")))
void seen_simd_f8_load_into(void* out, void* ptr) {
    *(__m256*)out = _mm256_loadu_ps((float*)ptr);
}

__attribute__((target("avx2")))
void* seen_simd_f8_splat(double val) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_set1_ps((float)val);
    return r;
}

__attribute__((target("avx2")))
void* seen_simd_f8_add(void* a, void* b) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_add_ps(*(__m256*)a, *(__m256*)b);
    return r;
}

__attribute__((target("avx2")))
void* seen_simd_f8_sub(void* a, void* b) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_sub_ps(*(__m256*)a, *(__m256*)b);
    return r;
}

__attribute__((target("avx2")))
void* seen_simd_f8_mul(void* a, void* b) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_mul_ps(*(__m256*)a, *(__m256*)b);
    return r;
}

__attribute__((target("avx2")))
void* seen_simd_f8_div(void* a, void* b) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_div_ps(*(__m256*)a, *(__m256*)b);
    return r;
}

__attribute__((target("avx2")))
void* seen_simd_f8_min(void* a, void* b) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_min_ps(*(__m256*)a, *(__m256*)b);
    return r;
}

__attribute__((target("avx2")))
void* seen_simd_f8_max(void* a, void* b) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_max_ps(*(__m256*)a, *(__m256*)b);
    return r;
}

__attribute__((target("avx2,sse3")))
double seen_simd_f8_sum(void* a) {
    __m256 v = *(__m256*)a;
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 sum4 = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehdup_ps(sum4);
    __m128 sums = _mm_add_ps(sum4, shuf);
    shuf = _mm_movehl_ps(shuf, sums);
    sums = _mm_add_ss(sums, shuf);
    return (double)_mm_cvtss_f32(sums);
}

__attribute__((target("avx2,sse3")))
double seen_simd_f8_dot(void* a, void* b) {
    __m256 prod = _mm256_mul_ps(*(__m256*)a, *(__m256*)b);
    __m128 lo = _mm256_castps256_ps128(prod);
    __m128 hi = _mm256_extractf128_ps(prod, 1);
    __m128 sum4 = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehdup_ps(sum4);
    __m128 sums = _mm_add_ps(sum4, shuf);
    shuf = _mm_movehl_ps(shuf, sums);
    sums = _mm_add_ss(sums, shuf);
    return (double)_mm_cvtss_f32(sums);
}

__attribute__((target("avx2")))
void* seen_simd_f8_load(void* ptr) {
    __m256* r = (__m256*)seen_simd_alloc((int64_t)sizeof(__m256), 32, "SIMD f8");
    *r = _mm256_loadu_ps((float*)ptr);
    return r;
}

__attribute__((target("avx2")))
void seen_simd_f8_store(void* vec, void* ptr) {
    _mm256_storeu_ps((float*)ptr, *(__m256*)vec);
}

// --- Auto-dispatch SIMD array operations ---

__attribute__((target("avx2,fma,sse3")))
static double seen_simd_reduce_sum_avx2(float* data, int64_t len) {
    double sum = 0.0;
    int64_t i = 0;
    __m256 acc = _mm256_setzero_ps();
    for (; i + 7 < len; i += 8) {
        __m256 v = _mm256_loadu_ps(data + i);
        acc = _mm256_add_ps(acc, v);
    }
    __m128 lo = _mm256_castps256_ps128(acc);
    __m128 hi = _mm256_extractf128_ps(acc, 1);
    __m128 sum4 = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehdup_ps(sum4);
    __m128 sums = _mm_add_ps(sum4, shuf);
    shuf = _mm_movehl_ps(shuf, sums);
    sums = _mm_add_ss(sums, shuf);
    sum = (double)_mm_cvtss_f32(sums);
    for (; i < len; i++) sum += (double)data[i];
    return sum;
}

double seen_simd_reduce_sum(void* arr_data, int64_t len) {
    float* data = (float*)arr_data;
    if (g_cpu_features.avx2 && g_cpu_features.fma && len >= 8) {
        return seen_simd_reduce_sum_avx2(data, len);
    }
    double sum = 0.0;
    for (int64_t i = 0; i < len; i++) sum += (double)data[i];
    return sum;
}

__attribute__((target("avx2,fma,sse3")))
static double seen_simd_dot_product_avx2(float* a, float* b, int64_t len) {
    double sum = 0.0;
    int64_t i = 0;
    __m256 acc = _mm256_setzero_ps();
    for (; i + 7 < len; i += 8) {
        __m256 va = _mm256_loadu_ps(a + i);
        __m256 vb = _mm256_loadu_ps(b + i);
        acc = _mm256_fmadd_ps(va, vb, acc);
    }
    __m128 lo = _mm256_castps256_ps128(acc);
    __m128 hi = _mm256_extractf128_ps(acc, 1);
    __m128 sum4 = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehdup_ps(sum4);
    __m128 sums = _mm_add_ps(sum4, shuf);
    shuf = _mm_movehl_ps(shuf, sums);
    sums = _mm_add_ss(sums, shuf);
    sum = (double)_mm_cvtss_f32(sums);
    for (; i < len; i++) sum += (double)a[i] * (double)b[i];
    return sum;
}

double seen_simd_dot_product(void* a_data, void* b_data, int64_t len) {
    float* a = (float*)a_data;
    float* b = (float*)b_data;
    if (g_cpu_features.avx2 && g_cpu_features.fma && len >= 8) {
        return seen_simd_dot_product_avx2(a, b, len);
    }
    double sum = 0.0;
    for (int64_t i = 0; i < len; i++) sum += (double)a[i] * (double)b[i];
    return sum;
}

__attribute__((target("avx2")))
static double seen_simd_reduce_min_avx2(float* data, int64_t len) {
    int64_t i = 8;
    __m256 acc = _mm256_loadu_ps(data);
    for (; i + 7 < len; i += 8) {
        __m256 v = _mm256_loadu_ps(data + i);
        acc = _mm256_min_ps(acc, v);
    }
    float lanes[8];
    _mm256_storeu_ps(lanes, acc);
    float min_val = lanes[0];
    for (int lane = 1; lane < 8; lane++) {
        if (lanes[lane] < min_val) min_val = lanes[lane];
    }
    for (; i < len; i++) {
        if (data[i] < min_val) min_val = data[i];
    }
    return (double)min_val;
}

__attribute__((target("avx2")))
static double seen_simd_reduce_max_avx2(float* data, int64_t len) {
    int64_t i = 8;
    __m256 acc = _mm256_loadu_ps(data);
    for (; i + 7 < len; i += 8) {
        __m256 v = _mm256_loadu_ps(data + i);
        acc = _mm256_max_ps(acc, v);
    }
    float lanes[8];
    _mm256_storeu_ps(lanes, acc);
    float max_val = lanes[0];
    for (int lane = 1; lane < 8; lane++) {
        if (lanes[lane] > max_val) max_val = lanes[lane];
    }
    for (; i < len; i++) {
        if (data[i] > max_val) max_val = data[i];
    }
    return (double)max_val;
}

double seen_simd_reduce_min(void* arr_data, int64_t len) {
    if (len <= 0) return 0.0;
    float* data = (float*)arr_data;
    if (g_cpu_features.avx2 && len >= 8) {
        return seen_simd_reduce_min_avx2(data, len);
    }
    float min_val = data[0];
    for (int64_t i = 1; i < len; i++) {
        if (data[i] < min_val) min_val = data[i];
    }
    return (double)min_val;
}

double seen_simd_reduce_max(void* arr_data, int64_t len) {
    if (len <= 0) return 0.0;
    float* data = (float*)arr_data;
    if (g_cpu_features.avx2 && len >= 8) {
        return seen_simd_reduce_max_avx2(data, len);
    }
    float max_val = data[0];
    for (int64_t i = 1; i < len; i++) {
        if (data[i] > max_val) max_val = data[i];
    }
    return (double)max_val;
}

__attribute__((target("avx2")))
static void seen_simd_prefix_sum_avx2(float* data, int64_t len) {
    float carry = 0.0f;
    int64_t i = 0;
    for (; i + 7 < len; i += 8) {
        __m256 x = _mm256_loadu_ps(data + i);
        __m256 t = _mm256_castsi256_ps(
            _mm256_slli_si256(_mm256_castps_si256(x), 4));
        x = _mm256_add_ps(x, t);
        t = _mm256_castsi256_ps(
            _mm256_slli_si256(_mm256_castps_si256(x), 8));
        x = _mm256_add_ps(x, t);

        __m128 lo = _mm256_castps256_ps128(x);
        __m128 hi = _mm256_extractf128_ps(x, 1);
        float low_total = _mm_cvtss_f32(_mm_shuffle_ps(lo, lo, 0xff));
        hi = _mm_add_ps(hi, _mm_set1_ps(low_total));
        x = _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1);
        x = _mm256_add_ps(x, _mm256_set1_ps(carry));
        _mm256_storeu_ps(data + i, x);
        carry = data[i + 7];
    }
    for (; i < len; i++) {
        carry += data[i];
        data[i] = carry;
    }
}

void seen_simd_prefix_sum(void* arr_data, int64_t len) {
    float* data = (float*)arr_data;
    if (g_cpu_features.avx2 && len >= 8) {
        seen_simd_prefix_sum_avx2(data, len);
        return;
    }
    for (int64_t i = 1; i < len; i++) {
        data[i] += data[i - 1];
    }
}

__attribute__((target("avx2")))
static double seen_simd_reduce_sum_f64_avx2(double* data, int64_t len) {
    int64_t i = 0;
    __m256d acc = _mm256_setzero_pd();
    for (; i + 3 < len; i += 4) {
        acc = _mm256_add_pd(acc, _mm256_loadu_pd(data + i));
    }
    double lanes[4];
    _mm256_storeu_pd(lanes, acc);
    double sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < len; i++) sum += data[i];
    return sum;
}

__attribute__((target("avx2")))
static double seen_simd_dot_product_f64_avx2(double* a, double* b, int64_t len) {
    int64_t i = 0;
    __m256d acc = _mm256_setzero_pd();
    for (; i + 3 < len; i += 4) {
        __m256d va = _mm256_loadu_pd(a + i);
        __m256d vb = _mm256_loadu_pd(b + i);
        acc = _mm256_add_pd(acc, _mm256_mul_pd(va, vb));
    }
    double lanes[4];
    _mm256_storeu_pd(lanes, acc);
    double sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < len; i++) sum += a[i] * b[i];
    return sum;
}

__attribute__((target("avx2")))
static double seen_simd_reduce_min_f64_avx2(double* data, int64_t len) {
    int64_t i = 4;
    __m256d acc = _mm256_loadu_pd(data);
    for (; i + 3 < len; i += 4) {
        acc = _mm256_min_pd(acc, _mm256_loadu_pd(data + i));
    }
    double lanes[4];
    _mm256_storeu_pd(lanes, acc);
    double min_val = lanes[0];
    for (int lane = 1; lane < 4; lane++) if (lanes[lane] < min_val) min_val = lanes[lane];
    for (; i < len; i++) if (data[i] < min_val) min_val = data[i];
    return min_val;
}

__attribute__((target("avx2")))
static double seen_simd_reduce_max_f64_avx2(double* data, int64_t len) {
    int64_t i = 4;
    __m256d acc = _mm256_loadu_pd(data);
    for (; i + 3 < len; i += 4) {
        acc = _mm256_max_pd(acc, _mm256_loadu_pd(data + i));
    }
    double lanes[4];
    _mm256_storeu_pd(lanes, acc);
    double max_val = lanes[0];
    for (int lane = 1; lane < 4; lane++) if (lanes[lane] > max_val) max_val = lanes[lane];
    for (; i < len; i++) if (data[i] > max_val) max_val = data[i];
    return max_val;
}

__attribute__((target("avx2")))
static void seen_simd_prefix_sum_f64_avx2(double* data, int64_t len) {
    double carry = 0.0;
    int64_t i = 0;
    for (; i + 3 < len; i += 4) {
        __m256d x = _mm256_loadu_pd(data + i);
        __m256d t = _mm256_castsi256_pd(
            _mm256_slli_si256(_mm256_castpd_si256(x), 8));
        x = _mm256_add_pd(x, t);
        __m128d lo = _mm256_castpd256_pd128(x);
        __m128d hi = _mm256_extractf128_pd(x, 1);
        double low_total = _mm_cvtsd_f64(_mm_unpackhi_pd(lo, lo));
        hi = _mm_add_pd(hi, _mm_set1_pd(low_total));
        x = _mm256_insertf128_pd(_mm256_castpd128_pd256(lo), hi, 1);
        x = _mm256_add_pd(x, _mm256_set1_pd(carry));
        _mm256_storeu_pd(data + i, x);
        carry = data[i + 3];
    }
    for (; i < len; i++) {
        carry += data[i];
        data[i] = carry;
    }
}

static double seen_simd_reduce_sum_f64_auto(double* data, int64_t len) {
    if (g_cpu_features.avx2 && len >= 4) return seen_simd_reduce_sum_f64_avx2(data, len);
    return seen_simd_reduce_sum_f64_scalar(data, len);
}

static double seen_simd_dot_product_f64_auto(double* a, double* b, int64_t len) {
    if (g_cpu_features.avx2 && len >= 4) return seen_simd_dot_product_f64_avx2(a, b, len);
    return seen_simd_dot_product_f64_scalar(a, b, len);
}

static double seen_simd_reduce_min_f64_auto(double* data, int64_t len) {
    if (g_cpu_features.avx2 && len >= 4) return seen_simd_reduce_min_f64_avx2(data, len);
    return seen_simd_reduce_min_f64_scalar(data, len);
}

static double seen_simd_reduce_max_f64_auto(double* data, int64_t len) {
    if (g_cpu_features.avx2 && len >= 4) return seen_simd_reduce_max_f64_avx2(data, len);
    return seen_simd_reduce_max_f64_scalar(data, len);
}

static void seen_simd_prefix_sum_f64_auto(double* data, int64_t len) {
    if (g_cpu_features.avx2 && len >= 4) {
        seen_simd_prefix_sum_f64_avx2(data, len);
        return;
    }
    seen_simd_prefix_sum_f64_scalar(data, len);
}

#elif defined(__aarch64__)
// ARM NEON implementations for AArch64
#include <arm_neon.h>

// --- 4-wide float (NEON) ---

void seen_simd_f4_splat_into(void* out, double val) {
    *(float32x4_t*)out = vdupq_n_f32((float)val);
}

void seen_simd_f4_add_into(void* out, void* a, void* b) {
    *(float32x4_t*)out = vaddq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
}

void seen_simd_f4_sub_into(void* out, void* a, void* b) {
    *(float32x4_t*)out = vsubq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
}

void seen_simd_f4_mul_into(void* out, void* a, void* b) {
    *(float32x4_t*)out = vmulq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
}

void seen_simd_f4_div_into(void* out, void* a, void* b) {
    *(float32x4_t*)out = vdivq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
}

void seen_simd_f4_min_into(void* out, void* a, void* b) {
    *(float32x4_t*)out = vminq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
}

void seen_simd_f4_max_into(void* out, void* a, void* b) {
    *(float32x4_t*)out = vmaxq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
}

void seen_simd_f4_load_into(void* out, void* ptr) {
    *(float32x4_t*)out = vld1q_f32((float*)ptr);
}

void* seen_simd_f4_splat(double val) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vdupq_n_f32((float)val);
    return r;
}

void* seen_simd_f4_add(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vaddq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
    return r;
}

void* seen_simd_f4_sub(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vsubq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
    return r;
}

void* seen_simd_f4_mul(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vmulq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
    return r;
}

void* seen_simd_f4_div(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vdivq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
    return r;
}

void* seen_simd_f4_min(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vminq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
    return r;
}

void* seen_simd_f4_max(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vmaxq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
    return r;
}

double seen_simd_f4_sum(void* a) {
    float32x4_t v = *(float32x4_t*)a;
    return (double)vaddvq_f32(v);
}

double seen_simd_f4_dot(void* a, void* b) {
    float32x4_t prod = vmulq_f32(*(float32x4_t*)a, *(float32x4_t*)b);
    return (double)vaddvq_f32(prod);
}

void* seen_simd_f4_load(void* ptr) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)sizeof(float32x4_t), 16, "SIMD f4 neon");
    *r = vld1q_f32((float*)ptr);
    return r;
}

void seen_simd_f4_store(void* vec, void* ptr) {
    vst1q_f32((float*)ptr, *(float32x4_t*)vec);
}

// --- 8-wide float (emulated with 2x NEON on AArch64) ---

void seen_simd_f8_splat_into(void* out, double val) {
    float32x4_t* r = (float32x4_t*)out;
    r[0] = vdupq_n_f32((float)val);
    r[1] = vdupq_n_f32((float)val);
}

void seen_simd_f8_add_into(void* out, void* a, void* b) {
    float32x4_t* r = (float32x4_t*)out;
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vaddq_f32(va[0], vb[0]);
    r[1] = vaddq_f32(va[1], vb[1]);
}

void seen_simd_f8_sub_into(void* out, void* a, void* b) {
    float32x4_t* r = (float32x4_t*)out;
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vsubq_f32(va[0], vb[0]);
    r[1] = vsubq_f32(va[1], vb[1]);
}

void seen_simd_f8_mul_into(void* out, void* a, void* b) {
    float32x4_t* r = (float32x4_t*)out;
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vmulq_f32(va[0], vb[0]);
    r[1] = vmulq_f32(va[1], vb[1]);
}

void seen_simd_f8_div_into(void* out, void* a, void* b) {
    float32x4_t* r = (float32x4_t*)out;
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vdivq_f32(va[0], vb[0]);
    r[1] = vdivq_f32(va[1], vb[1]);
}

void seen_simd_f8_min_into(void* out, void* a, void* b) {
    float32x4_t* r = (float32x4_t*)out;
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vminq_f32(va[0], vb[0]);
    r[1] = vminq_f32(va[1], vb[1]);
}

void seen_simd_f8_max_into(void* out, void* a, void* b) {
    float32x4_t* r = (float32x4_t*)out;
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vmaxq_f32(va[0], vb[0]);
    r[1] = vmaxq_f32(va[1], vb[1]);
}

void seen_simd_f8_load_into(void* out, void* ptr) {
    float32x4_t* r = (float32x4_t*)out;
    float* fp = (float*)ptr;
    r[0] = vld1q_f32(fp);
    r[1] = vld1q_f32(fp + 4);
}

void* seen_simd_f8_splat(double val) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    r[0] = vdupq_n_f32((float)val);
    r[1] = vdupq_n_f32((float)val);
    return r;
}

void* seen_simd_f8_add(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vaddq_f32(va[0], vb[0]);
    r[1] = vaddq_f32(va[1], vb[1]);
    return r;
}

void* seen_simd_f8_sub(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vsubq_f32(va[0], vb[0]);
    r[1] = vsubq_f32(va[1], vb[1]);
    return r;
}

void* seen_simd_f8_mul(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vmulq_f32(va[0], vb[0]);
    r[1] = vmulq_f32(va[1], vb[1]);
    return r;
}

void* seen_simd_f8_div(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vdivq_f32(va[0], vb[0]);
    r[1] = vdivq_f32(va[1], vb[1]);
    return r;
}

void* seen_simd_f8_min(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vminq_f32(va[0], vb[0]);
    r[1] = vminq_f32(va[1], vb[1]);
    return r;
}

void* seen_simd_f8_max(void* a, void* b) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    r[0] = vmaxq_f32(va[0], vb[0]);
    r[1] = vmaxq_f32(va[1], vb[1]);
    return r;
}

double seen_simd_f8_sum(void* a) {
    float32x4_t* v = (float32x4_t*)a;
    float32x4_t sum4 = vaddq_f32(v[0], v[1]);
    return (double)vaddvq_f32(sum4);
}

double seen_simd_f8_dot(void* a, void* b) {
    float32x4_t* va = (float32x4_t*)a;
    float32x4_t* vb = (float32x4_t*)b;
    float32x4_t p0 = vmulq_f32(va[0], vb[0]);
    float32x4_t p1 = vmulq_f32(va[1], vb[1]);
    float32x4_t sum4 = vaddq_f32(p0, p1);
    return (double)vaddvq_f32(sum4);
}

void* seen_simd_f8_load(void* ptr) {
    float32x4_t* r = (float32x4_t*)seen_simd_alloc(
        (int64_t)(2 * sizeof(float32x4_t)), 16, "SIMD f8 neon");
    float* fp = (float*)ptr;
    r[0] = vld1q_f32(fp);
    r[1] = vld1q_f32(fp + 4);
    return r;
}

void seen_simd_f8_store(void* vec, void* ptr) {
    float32x4_t* v = (float32x4_t*)vec;
    float* fp = (float*)ptr;
    vst1q_f32(fp, v[0]);
    vst1q_f32(fp + 4, v[1]);
}

// --- Auto-dispatch SIMD array operations (NEON) ---

double seen_simd_reduce_sum(void* arr_data, int64_t len) {
    float* data = (float*)arr_data;
    double sum = 0.0;
    int64_t i = 0;
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (; i + 3 < len; i += 4) {
        float32x4_t v = vld1q_f32(data + i);
        acc = vaddq_f32(acc, v);
    }
    sum = (double)vaddvq_f32(acc);
    for (; i < len; i++) sum += (double)data[i];
    return sum;
}

double seen_simd_dot_product(void* a_data, void* b_data, int64_t len) {
    float* a = (float*)a_data;
    float* b = (float*)b_data;
    double sum = 0.0;
    int64_t i = 0;
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (; i + 3 < len; i += 4) {
        float32x4_t va = vld1q_f32(a + i);
        float32x4_t vb = vld1q_f32(b + i);
        acc = vfmaq_f32(acc, va, vb);
    }
    sum = (double)vaddvq_f32(acc);
    for (; i < len; i++) sum += (double)a[i] * (double)b[i];
    return sum;
}

double seen_simd_reduce_min(void* arr_data, int64_t len) {
    if (len <= 0) return 0.0;
    float* data = (float*)arr_data;
    int64_t i = 4;
    float32x4_t acc = vld1q_f32(data);
    for (; i + 3 < len; i += 4) {
        acc = vminq_f32(acc, vld1q_f32(data + i));
    }
    float min_val = vminvq_f32(acc);
    for (; i < len; i++) if (data[i] < min_val) min_val = data[i];
    return (double)min_val;
}

double seen_simd_reduce_max(void* arr_data, int64_t len) {
    if (len <= 0) return 0.0;
    float* data = (float*)arr_data;
    int64_t i = 4;
    float32x4_t acc = vld1q_f32(data);
    for (; i + 3 < len; i += 4) {
        acc = vmaxq_f32(acc, vld1q_f32(data + i));
    }
    float max_val = vmaxvq_f32(acc);
    for (; i < len; i++) if (data[i] > max_val) max_val = data[i];
    return (double)max_val;
}

void seen_simd_prefix_sum(void* arr_data, int64_t len) {
    float* data = (float*)arr_data;
    float carry = 0.0f;
    int64_t i = 0;
    for (; i + 3 < len; i += 4) {
        float32x4_t v = vld1q_f32(data + i);
        float lanes[4];
        vst1q_f32(lanes, v);
        lanes[0] += carry;
        lanes[1] += lanes[0];
        lanes[2] += lanes[1];
        lanes[3] += lanes[2];
        carry = lanes[3];
        vst1q_f32(data + i, vld1q_f32(lanes));
    }
    for (; i < len; i++) {
        carry += data[i];
        data[i] = carry;
    }
}

static double seen_simd_reduce_sum_f64_auto(double* data, int64_t len) {
    double sum = 0.0;
    int64_t i = 0;
    float64x2_t acc = vdupq_n_f64(0.0);
    for (; i + 1 < len; i += 2) {
        acc = vaddq_f64(acc, vld1q_f64(data + i));
    }
    sum = vaddvq_f64(acc);
    for (; i < len; i++) sum += data[i];
    return sum;
}

static double seen_simd_dot_product_f64_auto(double* a, double* b, int64_t len) {
    double sum = 0.0;
    int64_t i = 0;
    float64x2_t acc = vdupq_n_f64(0.0);
    for (; i + 1 < len; i += 2) {
        acc = vfmaq_f64(acc, vld1q_f64(a + i), vld1q_f64(b + i));
    }
    sum = vaddvq_f64(acc);
    for (; i < len; i++) sum += a[i] * b[i];
    return sum;
}

static double seen_simd_reduce_min_f64_auto(double* data, int64_t len) {
    if (len <= 0) return 0.0;
    int64_t i = 2;
    float64x2_t acc = vld1q_f64(data);
    for (; i + 1 < len; i += 2) {
        acc = vminq_f64(acc, vld1q_f64(data + i));
    }
    double min_val = vminvq_f64(acc);
    for (; i < len; i++) if (data[i] < min_val) min_val = data[i];
    return min_val;
}

static double seen_simd_reduce_max_f64_auto(double* data, int64_t len) {
    if (len <= 0) return 0.0;
    int64_t i = 2;
    float64x2_t acc = vld1q_f64(data);
    for (; i + 1 < len; i += 2) {
        acc = vmaxq_f64(acc, vld1q_f64(data + i));
    }
    double max_val = vmaxvq_f64(acc);
    for (; i < len; i++) if (data[i] > max_val) max_val = data[i];
    return max_val;
}

static void seen_simd_prefix_sum_f64_auto(double* data, int64_t len) {
    double carry = 0.0;
    int64_t i = 0;
    for (; i + 1 < len; i += 2) {
        float64x2_t v = vld1q_f64(data + i);
        double lanes[2];
        vst1q_f64(lanes, v);
        lanes[0] += carry;
        lanes[1] += lanes[0];
        carry = lanes[1];
        vst1q_f64(data + i, vld1q_f64(lanes));
    }
    for (; i < len; i++) {
        carry += data[i];
        data[i] = carry;
    }
}

#else
// Scalar fallback implementations for RISC-V, WASM, and other architectures

static void scalar_f4_binop(void* a, void* b, void* r, int op);
static void scalar_f8_binop(void* a, void* b, void* r, int op);

void seen_simd_f4_splat_into(void* out, double val) {
    float* r = (float*)out;
    for (int i = 0; i < 4; i++) r[i] = (float)val;
}

void seen_simd_f4_add_into(void* out, void* a, void* b) { scalar_f4_binop(a, b, out, 0); }
void seen_simd_f4_sub_into(void* out, void* a, void* b) { scalar_f4_binop(a, b, out, 1); }
void seen_simd_f4_mul_into(void* out, void* a, void* b) { scalar_f4_binop(a, b, out, 2); }
void seen_simd_f4_div_into(void* out, void* a, void* b) { scalar_f4_binop(a, b, out, 3); }
void seen_simd_f4_min_into(void* out, void* a, void* b) { scalar_f4_binop(a, b, out, 4); }
void seen_simd_f4_max_into(void* out, void* a, void* b) { scalar_f4_binop(a, b, out, 5); }
void seen_simd_f4_load_into(void* out, void* ptr) { memcpy(out, ptr, 4 * sizeof(float)); }

void* seen_simd_f4_splat(double val) {
    float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)),
        16, "SIMD f4 scalar");
    for (int i = 0; i < 4; i++) r[i] = (float)val;
    return r;
}

static void scalar_f4_binop(void* a, void* b, void* r, int op) {
    float* fa = (float*)a; float* fb = (float*)b; float* fr = (float*)r;
    for (int i = 0; i < 4; i++) {
        switch(op) {
            case 0: fr[i] = fa[i] + fb[i]; break;
            case 1: fr[i] = fa[i] - fb[i]; break;
            case 2: fr[i] = fa[i] * fb[i]; break;
            case 3: fr[i] = fb[i] != 0.0f ? fa[i] / fb[i] : 0.0f; break;
            case 4: fr[i] = fa[i] < fb[i] ? fa[i] : fb[i]; break;
            case 5: fr[i] = fa[i] > fb[i] ? fa[i] : fb[i]; break;
        }
    }
}

void* seen_simd_f4_add(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)), 16, "SIMD f4 scalar"); scalar_f4_binop(a,b,r,0); return r; }
void* seen_simd_f4_sub(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)), 16, "SIMD f4 scalar"); scalar_f4_binop(a,b,r,1); return r; }
void* seen_simd_f4_mul(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)), 16, "SIMD f4 scalar"); scalar_f4_binop(a,b,r,2); return r; }
void* seen_simd_f4_div(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)), 16, "SIMD f4 scalar"); scalar_f4_binop(a,b,r,3); return r; }
void* seen_simd_f4_min(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)), 16, "SIMD f4 scalar"); scalar_f4_binop(a,b,r,4); return r; }
void* seen_simd_f4_max(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)), 16, "SIMD f4 scalar"); scalar_f4_binop(a,b,r,5); return r; }

double seen_simd_f4_sum(void* a) {
    float* f = (float*)a;
    return (double)(f[0] + f[1] + f[2] + f[3]);
}

double seen_simd_f4_dot(void* a, void* b) {
    float* fa = (float*)a; float* fb = (float*)b;
    return (double)(fa[0]*fb[0] + fa[1]*fb[1] + fa[2]*fb[2] + fa[3]*fb[3]);
}

void* seen_simd_f4_load(void* ptr) {
    float* r = (float*)seen_simd_alloc((int64_t)(4 * sizeof(float)),
        16, "SIMD f4 scalar");
    memcpy(r, ptr, 4 * sizeof(float));
    return r;
}

void seen_simd_f4_store(void* vec, void* ptr) {
    memcpy(ptr, vec, 4 * sizeof(float));
}

void* seen_simd_f8_splat(double val) {
    float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)),
        32, "SIMD f8 scalar");
    for (int i = 0; i < 8; i++) r[i] = (float)val;
    return r;
}

void seen_simd_f8_splat_into(void* out, double val) {
    float* r = (float*)out;
    for (int i = 0; i < 8; i++) r[i] = (float)val;
}

void seen_simd_f8_add_into(void* out, void* a, void* b) { scalar_f8_binop(a, b, out, 0); }
void seen_simd_f8_sub_into(void* out, void* a, void* b) { scalar_f8_binop(a, b, out, 1); }
void seen_simd_f8_mul_into(void* out, void* a, void* b) { scalar_f8_binop(a, b, out, 2); }
void seen_simd_f8_div_into(void* out, void* a, void* b) { scalar_f8_binop(a, b, out, 3); }
void seen_simd_f8_min_into(void* out, void* a, void* b) { scalar_f8_binop(a, b, out, 4); }
void seen_simd_f8_max_into(void* out, void* a, void* b) { scalar_f8_binop(a, b, out, 5); }
void seen_simd_f8_load_into(void* out, void* ptr) { memcpy(out, ptr, 8 * sizeof(float)); }

static void scalar_f8_binop(void* a, void* b, void* r, int op) {
    float* fa = (float*)a; float* fb = (float*)b; float* fr = (float*)r;
    for (int i = 0; i < 8; i++) {
        switch(op) {
            case 0: fr[i] = fa[i] + fb[i]; break;
            case 1: fr[i] = fa[i] - fb[i]; break;
            case 2: fr[i] = fa[i] * fb[i]; break;
            case 3: fr[i] = fb[i] != 0.0f ? fa[i] / fb[i] : 0.0f; break;
            case 4: fr[i] = fa[i] < fb[i] ? fa[i] : fb[i]; break;
            case 5: fr[i] = fa[i] > fb[i] ? fa[i] : fb[i]; break;
        }
    }
}

void* seen_simd_f8_add(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)), 32, "SIMD f8 scalar"); scalar_f8_binop(a,b,r,0); return r; }
void* seen_simd_f8_sub(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)), 32, "SIMD f8 scalar"); scalar_f8_binop(a,b,r,1); return r; }
void* seen_simd_f8_mul(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)), 32, "SIMD f8 scalar"); scalar_f8_binop(a,b,r,2); return r; }
void* seen_simd_f8_div(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)), 32, "SIMD f8 scalar"); scalar_f8_binop(a,b,r,3); return r; }
void* seen_simd_f8_min(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)), 32, "SIMD f8 scalar"); scalar_f8_binop(a,b,r,4); return r; }
void* seen_simd_f8_max(void* a, void* b) { float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)), 32, "SIMD f8 scalar"); scalar_f8_binop(a,b,r,5); return r; }

double seen_simd_f8_sum(void* a) {
    float* f = (float*)a;
    double sum = 0.0;
    for (int i = 0; i < 8; i++) sum += (double)f[i];
    return sum;
}

double seen_simd_f8_dot(void* a, void* b) {
    float* fa = (float*)a; float* fb = (float*)b;
    double sum = 0.0;
    for (int i = 0; i < 8; i++) sum += (double)fa[i] * (double)fb[i];
    return sum;
}

void* seen_simd_f8_load(void* ptr) {
    float* r = (float*)seen_simd_alloc((int64_t)(8 * sizeof(float)),
        32, "SIMD f8 scalar");
    memcpy(r, ptr, 8 * sizeof(float));
    return r;
}

void seen_simd_f8_store(void* vec, void* ptr) {
    memcpy(ptr, vec, 8 * sizeof(float));
}

double seen_simd_reduce_sum(void* arr_data, int64_t len) {
    float* data = (float*)arr_data;
    double sum = 0.0;
    for (int64_t i = 0; i < len; i++) sum += (double)data[i];
    return sum;
}

double seen_simd_dot_product(void* a_data, void* b_data, int64_t len) {
    float* a = (float*)a_data;
    float* b = (float*)b_data;
    double sum = 0.0;
    for (int64_t i = 0; i < len; i++) sum += (double)a[i] * (double)b[i];
    return sum;
}

double seen_simd_reduce_min(void* arr_data, int64_t len) {
    if (len <= 0) return 0.0;
    float* data = (float*)arr_data;
    float min_val = data[0];
    for (int64_t i = 1; i < len; i++) if (data[i] < min_val) min_val = data[i];
    return (double)min_val;
}

double seen_simd_reduce_max(void* arr_data, int64_t len) {
    if (len <= 0) return 0.0;
    float* data = (float*)arr_data;
    float max_val = data[0];
    for (int64_t i = 1; i < len; i++) if (data[i] > max_val) max_val = data[i];
    return (double)max_val;
}

void seen_simd_prefix_sum(void* arr_data, int64_t len) {
    float* data = (float*)arr_data;
    for (int64_t i = 1; i < len; i++) data[i] += data[i - 1];
}

static double seen_simd_reduce_sum_f64_auto(double* data, int64_t len) {
    return seen_simd_reduce_sum_f64_scalar(data, len);
}

static double seen_simd_dot_product_f64_auto(double* a, double* b, int64_t len) {
    return seen_simd_dot_product_f64_scalar(a, b, len);
}

static double seen_simd_reduce_min_f64_auto(double* data, int64_t len) {
    return seen_simd_reduce_min_f64_scalar(data, len);
}

static double seen_simd_reduce_max_f64_auto(double* data, int64_t len) {
    return seen_simd_reduce_max_f64_scalar(data, len);
}

static void seen_simd_prefix_sum_f64_auto(double* data, int64_t len) {
    seen_simd_prefix_sum_f64_scalar(data, len);
}

#endif // x86_64 / aarch64 / scalar

int64_t __simd_f4_splat(double val) { return (int64_t)(intptr_t)seen_simd_f4_splat(val); }
int64_t __simd_f4_load(int64_t ptr) { return (int64_t)(intptr_t)seen_simd_f4_load((void*)(intptr_t)ptr); }
void __simd_f4_store(int64_t vec, int64_t ptr) { seen_simd_f4_store((void*)(intptr_t)vec, (void*)(intptr_t)ptr); }
int64_t __simd_f4_add(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f4_add((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f4_sub(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f4_sub((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f4_mul(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f4_mul((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f4_div(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f4_div((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f4_min(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f4_min((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f4_max(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f4_max((void*)(intptr_t)a, (void*)(intptr_t)b); }
double __simd_f4_sum(int64_t a) { return seen_simd_f4_sum((void*)(intptr_t)a); }
double __simd_f4_dot(int64_t a, int64_t b) { return seen_simd_f4_dot((void*)(intptr_t)a, (void*)(intptr_t)b); }

int64_t __simd_f8_splat(double val) { return (int64_t)(intptr_t)seen_simd_f8_splat(val); }
int64_t __simd_f8_load(int64_t ptr) { return (int64_t)(intptr_t)seen_simd_f8_load((void*)(intptr_t)ptr); }
void __simd_f8_store(int64_t vec, int64_t ptr) { seen_simd_f8_store((void*)(intptr_t)vec, (void*)(intptr_t)ptr); }
int64_t __simd_f8_add(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f8_add((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f8_sub(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f8_sub((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f8_mul(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f8_mul((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f8_div(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f8_div((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f8_min(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f8_min((void*)(intptr_t)a, (void*)(intptr_t)b); }
int64_t __simd_f8_max(int64_t a, int64_t b) { return (int64_t)(intptr_t)seen_simd_f8_max((void*)(intptr_t)a, (void*)(intptr_t)b); }
double __simd_f8_sum(int64_t a) { return seen_simd_f8_sum((void*)(intptr_t)a); }
double __simd_f8_dot(int64_t a, int64_t b) { return seen_simd_f8_dot((void*)(intptr_t)a, (void*)(intptr_t)b); }

double __simd_reduce_sum(SeenArray* arr, int64_t len) {
    double* data = seen_simd_array_f64_data(arr, &len);
    if (!data || len <= 0) return 0.0;
    return seen_simd_reduce_sum_f64_auto(data, len);
}

double __simd_dot_product(SeenArray* a_arr, SeenArray* b_arr, int64_t len) {
    int64_t a_len = len;
    int64_t b_len = len;
    double* a = seen_simd_array_f64_data(a_arr, &a_len);
    double* b = seen_simd_array_f64_data(b_arr, &b_len);
    if (!a || !b) return 0.0;
    if (a_len < len) len = a_len;
    if (b_len < len) len = b_len;
    if (len <= 0) return 0.0;
    return seen_simd_dot_product_f64_auto(a, b, len);
}

double __simd_reduce_min(SeenArray* arr, int64_t len) {
    double* data = seen_simd_array_f64_data(arr, &len);
    if (!data || len <= 0) return 0.0;
    return seen_simd_reduce_min_f64_auto(data, len);
}

double __simd_reduce_max(SeenArray* arr, int64_t len) {
    double* data = seen_simd_array_f64_data(arr, &len);
    if (!data || len <= 0) return 0.0;
    return seen_simd_reduce_max_f64_auto(data, len);
}

void __simd_prefix_sum(SeenArray* arr, int64_t len) {
    double* data = seen_simd_array_f64_data(arr, &len);
    if (!data || len <= 0) return;
    seen_simd_prefix_sum_f64_auto(data, len);
}

// ============================================================================
// HashMap<K,V> Runtime - Open addressing with linear probing (SOA layout)
// Layout: { keys*, values*, states*, capacity, length, tombstones }
// Removal uses backward-shift deletion; `tombstones` stays 0 and is kept only
// for layout compatibility.
// SOA = Struct-of-Arrays: states[] is contiguous for cache-friendly probing
// ============================================================================

typedef struct {
    int64_t* keys;
    int64_t* values;
    uint8_t* states;     // 0=empty, 1=occupied
    int64_t capacity;
    int64_t length;
    int64_t tombstones;
} SeenHashMap;

typedef void (*SeenMapDrop)(int64_t);

/* Private metadata lives immediately before states[0], leaving the public
 * six-field, 48-byte header and strict pool release geometry unchanged. */
typedef struct {
    SeenMapDrop drop_key;
    SeenMapDrop drop_value;
} SeenHashMapCallbacks;

static SeenHashMapCallbacks* hashmap_callbacks(void* pointer) {
    SeenHashMap* map = (SeenHashMap*)pointer;
    if (!map || !map->states) return NULL;
    return (SeenHashMapCallbacks*)(map->states - sizeof(SeenHashMapCallbacks));
}

void HashMap_setDropCallbacks(void* pointer, SeenMapDrop drop_key,
    SeenMapDrop drop_value) {
    SeenHashMapCallbacks* metadata = hashmap_callbacks(pointer);
    if (!metadata) return;
    if (drop_key) metadata->drop_key = drop_key;
    if (drop_value) metadata->drop_value = drop_value;
}

static void hashmap_clear_owned(void* pointer, size_t key_size,
    size_t value_size) {
    SeenHashMap* map = (SeenHashMap*)pointer;
    SeenHashMapCallbacks* metadata = hashmap_callbacks(pointer);
    if (!metadata) return;
    SeenHashMapCallbacks callbacks = *metadata;
    map->length = 0;
    map->tombstones = 0;
    /* Word keys and values without drop callbacks own nothing: marking every
     * slot empty is the whole clear, and the slots need no visit. */
    if (key_size != sizeof(SeenString) && value_size != sizeof(SeenString) &&
        !callbacks.drop_key && !callbacks.drop_value) {
        memset(map->states, 0, (size_t)map->capacity);
        return;
    }
    for (int64_t i = 0; i < map->capacity; ++i) {
        if (map->states[i] != 1) continue;
        map->states[i] = 0;
        if (key_size == sizeof(SeenString)) {
            SeenString key = ((SeenString*)map->keys)[i];
            memset(&((SeenString*)map->keys)[i], 0, sizeof(key));
            if (seen_string_rc_active()) seen_str_release(key);
        } else {
            int64_t key = map->keys[i]; map->keys[i] = 0;
            if (key && callbacks.drop_key) callbacks.drop_key(key);
        }
        if (value_size == sizeof(SeenString)) {
            SeenString value = ((SeenString*)map->values)[i];
            memset(&((SeenString*)map->values)[i], 0, sizeof(value));
            if (seen_string_rc_active()) seen_str_release(value);
        } else {
            int64_t value = map->values[i]; map->values[i] = 0;
            if (value && callbacks.drop_value) callbacks.drop_value(value);
        }
    }
}
static bool hashmap_try_constructor_geometry(int64_t, size_t, size_t,
    int64_t*, int64_t*);
static int hashmap_try_put_raw(void*, int64_t, int64_t, SeenMapDrop, SeenMapDrop, int64_t*);
static int hashmap_try_put_raw_str(void*, SeenString, int64_t, SeenMapDrop, SeenMapDrop, int64_t*);
static int hashmap_try_put_raw_str_str(void*, SeenString, SeenString, SeenMapDrop, SeenMapDrop, int64_t*);
static int hashmap_try_put_raw_int_str(void*, int64_t, SeenString, SeenMapDrop, SeenMapDrop, int64_t*);

static inline int64_t hashmap_max_entries(int64_t capacity);

static uint64_t hashmap_hash_int(int64_t key) {
    uint64_t h = (uint64_t)key;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

/* Removal shifts the rest of the probe run back into the hole, so the table
 * never holds tombstones: lookups stop at the first empty slot of a run that
 * is as short as the live entries allow, and insert/remove churn at a steady
 * size never forces a rehash or growth. */
#define SEEN_HASHMAP_DEFINE_ERASE(NAME, MAP_TYPE, HASH)                       \
static void NAME(MAP_TYPE* map, int64_t hole) {                               \
    int64_t mask = map->capacity - 1;                                         \
    int64_t next = hole;                                                      \
    for (;;) {                                                                \
        next = (next + 1) & mask;                                             \
        if (map->states[next] != 1) break;                                    \
        int64_t home = (int64_t)(HASH(map->keys[next]) & (uint64_t)mask);     \
        /* The entry stays when its home slot lies in (hole, next]. */        \
        bool stays = hole <= next ? (home > hole && home <= next)             \
                                  : (home > hole || home <= next);            \
        if (!stays) {                                                         \
            map->keys[hole] = map->keys[next];                                \
            map->values[hole] = map->values[next];                            \
            hole = next;                                                      \
        }                                                                     \
    }                                                                         \
    map->states[hole] = 0;                                                    \
    map->length--;                                                            \
}

SEEN_HASHMAP_DEFINE_ERASE(hashmap_erase_int_int, SeenHashMap, hashmap_hash_int)

static void* hashmap_alloc_array(const void* owner, int64_t count, size_t element_size,
                                 bool zeroed, const char* context) {
    if (count <= 0) count = 1;
    if (element_size == 0 ||
        (uint64_t)count > ((uint64_t)-1) / (uint64_t)element_size) {
        seen_oom_abort(context, (size_t)-1);
    }
    size_t bytes = (size_t)count * element_size;
    /* Map tables belong to their map header, which the pool releases
     * together with them (seen_pool_release_owner). They are not reported to
     * an allocation observer: an owner that recorded both the header and the
     * table would release the table twice. Releases of untracked addresses
     * are ignored by observers, so growing a table needs nothing further. */
    seen_allocation_observer_nested++;
    // The header (owner NULL) goes to the routing target; storage follows it.
    void* ptr = zeroed ? seen_container_try_calloc(owner, count, (int64_t)element_size)
                       : seen_container_try_alloc(owner, (int64_t)bytes);
    seen_allocation_observer_nested--;
    if (!ptr) seen_oom_abort(context, bytes);
    return ptr;
}

static uint8_t* hashmap_alloc_states(const void* owner, int64_t capacity,
    const char* context) {
    if (capacity < 0 || capacity > INT64_MAX - (int64_t)sizeof(SeenHashMapCallbacks))
        seen_oom_abort(context, capacity);
    uint8_t* allocation = hashmap_alloc_array(owner,
        capacity + (int64_t)sizeof(SeenHashMapCallbacks), 1, true, context);
    return allocation + sizeof(SeenHashMapCallbacks);
}

/* Resizing transfers entries, then releases both storage and its reservation. */
static void hashmap_release_storage(void *keys, void *values, void *states,
                                    int64_t capacity, size_t key_size,
                                    size_t value_size) {
    size_t largest = key_size > value_size ? key_size : value_size;
    if (capacity < 0 || largest == 0 ||
        (uint64_t)capacity > (uint64_t)INT64_MAX / largest)
        seen_oom_abort("HashMap storage geometry", capacity);
    seen_runtime_free_budgeted(keys, capacity * (int64_t)key_size);
    seen_runtime_free_budgeted(values, capacity * (int64_t)value_size);
    if (states) seen_runtime_free_budgeted(
        (uint8_t*)states - sizeof(SeenHashMapCallbacks),
        capacity + (int64_t)sizeof(SeenHashMapCallbacks));
}


/* A HashMap header of owner kind `kind` (0 int/int, 1 str/int, 2 str/str,
 * 3 int/str). Outside a region it is a pool owner slot, whose release
 * (seen_pool_free(map, 48), what compiled code emits for map.free()) also
 * releases the table. Inside a routed region it comes from the region like
 * any value, and its storage follows it there (design rule R1). */
static void* hashmap_alloc_header(unsigned kind, size_t header_size,
                                  const char* context) {
    if (__builtin_expect(seen_route_target_tls != NULL, 0))
        return hashmap_alloc_array(NULL, 1, header_size, false, context);
    return seen_pool_alloc_owner(kind, context);
}

/* Destroy a HashMap (any of the four layouts, which share keys, values,
 * states, capacity in that order): its entries, storage and header.
 * In a region the storage remains, while entry payloads are released.
 * Releasing the owner slot releases the storage (seen_pool_release_owner). */
static void hashmap_destroy(void* mapPtr, void* keys, void* values, void* states,
    int64_t capacity, size_t key_size, size_t value_size, size_t header_size) {
    (void)keys; (void)values; (void)states; (void)capacity;
    (void)key_size; (void)value_size;
    if (!mapPtr) return;
    hashmap_clear_owned(mapPtr, key_size, value_size);
    if (seen_container_in_region(mapPtr)) return;
    if (header_size != POOL_OWNER_SLOT)
        seen_oom_abort("HashMap header geometry", (int64_t)header_size);
    seen_pool_free(mapPtr, POOL_OWNER_SLOT);
}

void HashMap_free(void* mapPtr) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    if (!map) return;
    hashmap_destroy(map, map->keys, map->values, map->states, map->capacity,
        sizeof(int64_t), sizeof(int64_t), sizeof(SeenHashMap));
}

void* HashMap_new(void) {
    SeenHashMap* map = (SeenHashMap*)hashmap_alloc_header(0, sizeof(SeenHashMap),
        "HashMap_new header");
    map->capacity = 16;
    map->keys = (int64_t*)hashmap_alloc_array(map, map->capacity,
        sizeof(int64_t), false, "HashMap_new keys");
    map->values = (int64_t*)hashmap_alloc_array(map, map->capacity,
        sizeof(int64_t), false, "HashMap_new values");
    map->states = hashmap_alloc_states(map, map->capacity, "HashMap_new states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

void* HashMap_new_with_capacity(int64_t capacity) {
    int64_t cap = 0, requested = 0;
    if (!hashmap_try_constructor_geometry(capacity, sizeof(int64_t),
        sizeof(int64_t), &cap, &requested))
        seen_oom_abort("HashMap capacity geometry", requested);
    SeenHashMap* map = (SeenHashMap*)hashmap_alloc_header(0, sizeof(SeenHashMap),
        "HashMap_new_with_capacity header");
    map->capacity = cap;
    map->keys = (int64_t*)hashmap_alloc_array(map, cap, sizeof(int64_t),
        false, "HashMap_new_with_capacity keys");
    map->values = (int64_t*)hashmap_alloc_array(map, cap, sizeof(int64_t),
        false, "HashMap_new_with_capacity values");
    map->states = hashmap_alloc_states(map, cap, "HashMap_new_with_capacity states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

bool HashMap_insert(void* mapPtr, int64_t key, int64_t value) {
    int64_t requested = 0;
    int status = hashmap_try_put_raw(mapPtr, key, value, NULL, NULL, &requested);
    if (!status) seen_oom_abort("HashMap insert", requested);
    return status == 1;
}

int64_t HashMap_get(void* mapPtr, int64_t key) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) {
            return BTreeMap_make_none();
        }
        if (map->states[idx] == 1 && map->keys[idx] == key) {
            return BTreeMap_make_some(map->values[idx]);
        }
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_getOrDefault(void* mapPtr, int64_t key, int64_t defaultValue) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return defaultValue;
        if (map->states[idx] == 1 && map->keys[idx] == key)
            return map->values[idx];
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_getUnchecked(void* mapPtr, int64_t key) {
    return HashMap_getOrDefault(mapPtr, key, 0);
}

bool HashMap_containsKey(void* mapPtr, int64_t key) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return false;
        if (map->states[idx] == 1 && map->keys[idx] == key) return true;
        idx = (idx + 1) & mask;
    }
}

bool HashMap_containsValue(void* mapPtr, int64_t value) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1 && map->values[i] == value) {
            return true;
        }
    }
    return false;
}

int64_t HashMap_remove(void* mapPtr, int64_t key) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) {
            return BTreeMap_make_none();
        }
        if (map->states[idx] == 1 && map->keys[idx] == key) {
            int64_t val = map->values[idx];
            int64_t stored_key = map->keys[idx];
            hashmap_erase_int_int(map, idx);
            SeenHashMapCallbacks* callbacks = hashmap_callbacks(map);
            if (stored_key && callbacks->drop_key) callbacks->drop_key(stored_key);
            return BTreeMap_make_some(val);
        }
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_removeOrDefault(void* mapPtr, int64_t key, int64_t defaultValue) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) {
            return defaultValue;
        }
        if (map->states[idx] == 1 && map->keys[idx] == key) {
            int64_t val = map->values[idx];
            int64_t stored_key = map->keys[idx];
            hashmap_erase_int_int(map, idx);
            SeenHashMapCallbacks* callbacks = hashmap_callbacks(map);
            if (stored_key && callbacks->drop_key) callbacks->drop_key(stored_key);
            SeenMapDrop drop = hashmap_callbacks(map)->drop_value;
            if (defaultValue && drop) drop(defaultValue);
            return val;
        }
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_removeUnchecked(void* mapPtr, int64_t key) {
    return HashMap_removeOrDefault(mapPtr, key, 0);
}

SeenArray* HashMap_keys(void* mapPtr) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_i64(array, map->keys[i]);
        }
    }
    return array;
}

SeenArray* HashMap_values(void* mapPtr) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_i64(array, map->values[i]);
        }
    }
    return array;
}

int64_t HashMap_size(void* mapPtr) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    return map->length;
}

void HashMap_clear(void* mapPtr) {
    hashmap_clear_owned(mapPtr, sizeof(int64_t), sizeof(int64_t));
}

// ============================================================================
// HashMap<String, Int> Runtime (SOA layout)
// ============================================================================

typedef struct {
    SeenString* keys;
    int64_t* values;
    uint8_t* states;
    int64_t capacity;
    int64_t length;
    int64_t tombstones;
} SeenHashMapStr;


SEEN_HASHMAP_DEFINE_ERASE(hashmap_erase_str_int, SeenHashMapStr, Map_hash_key)


void HashMap_free_str(void* mapPtr) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    if (!map) return;
    hashmap_destroy(map, map->keys, map->values, map->states, map->capacity,
        sizeof(SeenString), sizeof(int64_t), sizeof(SeenHashMapStr));
}

/* Automatic drop (FEL-3118): call the value type's drop glue for every
 * occupied slot of a HashMap with 8-byte values. Every map variant shares the
 * SeenHashMap header layout { keys, values, states, capacity, ... }. The map
 * itself is then released by its HashMap_free* destroy function. */
void seen_hashmap_drop_values(void* mapPtr, void (*drop_value)(int64_t)) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    if (!map || !drop_value || !map->values || !map->states) return;
    int64_t* values = (int64_t*)map->values;
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            int64_t value = values[i]; values[i] = 0;
            if (value) drop_value(value);
        }
    }
}

void seen_hashmap_drop_keys(void* mapPtr, void (*drop_key)(int64_t)) {
    SeenHashMap* map = (SeenHashMap*)mapPtr;
    if (!map || !drop_key || !map->keys || !map->states) return;
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            int64_t key = map->keys[i]; map->keys[i] = 0;
            if (key) drop_key(key);
        }
    }
}

void* HashMap_new_str(void) {
    SeenHashMapStr* map = (SeenHashMapStr*)hashmap_alloc_header(1, sizeof(SeenHashMapStr),
        "HashMap_new_str header");
    map->capacity = 16;
    map->keys = (SeenString*)hashmap_alloc_array(map, map->capacity,
        sizeof(SeenString), false, "HashMap_new_str keys");
    map->values = (int64_t*)hashmap_alloc_array(map, map->capacity,
        sizeof(int64_t), false, "HashMap_new_str values");
    map->states = hashmap_alloc_states(map, map->capacity, "HashMap_new_str states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

void* HashMap_new_str_with_capacity(int64_t capacity) {
    int64_t cap = 0, requested = 0;
    if (!hashmap_try_constructor_geometry(capacity, sizeof(SeenString),
        sizeof(int64_t), &cap, &requested))
        seen_oom_abort("HashMap capacity geometry", requested);
    SeenHashMapStr* map = (SeenHashMapStr*)hashmap_alloc_header(1, sizeof(SeenHashMapStr),
        "HashMap_new_str_with_capacity header");
    map->capacity = cap;
    map->keys = (SeenString*)hashmap_alloc_array(map, cap, sizeof(SeenString),
        false, "HashMap_new_str_with_capacity keys");
    map->values = (int64_t*)hashmap_alloc_array(map, cap, sizeof(int64_t),
        false, "HashMap_new_str_with_capacity values");
    map->states = hashmap_alloc_states(map, cap, "HashMap_new_str_with_capacity states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

bool HashMap_insert_str(void* mapPtr, SeenString key, int64_t value) {
    int64_t requested = 0;
    int status = hashmap_try_put_raw_str(mapPtr, key, value, NULL, NULL, &requested);
    if (!status) seen_oom_abort("HashMap insert", requested);
    return status == 1;
}

int64_t HashMap_get_str(void* mapPtr, SeenString key) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return BTreeMap_make_none();
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) {
            return BTreeMap_make_some(map->values[idx]);
        }
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_getOrDefault_str(void* mapPtr, SeenString key, int64_t defaultValue) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return defaultValue;
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key))
            return map->values[idx];
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_getUnchecked_str(void* mapPtr, SeenString key) {
    return HashMap_getOrDefault_str(mapPtr, key, 0);
}

bool HashMap_containsKey_str(void* mapPtr, SeenString key) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return false;
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) return true;
        idx = (idx + 1) & mask;
    }
}

bool HashMap_containsValue_str(void* mapPtr, int64_t value) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1 && map->values[i] == value) {
            return true;
        }
    }
    return false;
}

int64_t HashMap_remove_str(void* mapPtr, SeenString key) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return BTreeMap_make_none();
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) {
            int64_t val = map->values[idx];
            if (seen_string_rc_active()) seen_str_release(map->keys[idx]);
            hashmap_erase_str_int(map, idx);
            return BTreeMap_make_some(val);
        }
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_removeOrDefault_str(void* mapPtr, SeenString key, int64_t defaultValue) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return defaultValue;
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) {
            int64_t val = map->values[idx];
            if (seen_string_rc_active()) seen_str_release(map->keys[idx]);
            hashmap_erase_str_int(map, idx);
            SeenMapDrop drop = hashmap_callbacks(map)->drop_value;
            if (defaultValue && drop) drop(defaultValue);
            return val;
        }
        idx = (idx + 1) & mask;
    }
}

int64_t HashMap_removeUnchecked_str(void* mapPtr, SeenString key) {
    return HashMap_removeOrDefault_str(mapPtr, key, 0);
}

SeenArray* HashMap_keys_str(void* mapPtr) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_str(array, map->keys[i]);
        }
    }
    return array;
}

SeenArray* HashMap_values_str(void* mapPtr) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_i64(array, map->values[i]);
        }
    }
    return array;
}

int64_t HashMap_size_str(void* mapPtr) {
    SeenHashMapStr* map = (SeenHashMapStr*)mapPtr;
    return map->length;
}

void HashMap_clear_str(void* mapPtr) {
    hashmap_clear_owned(mapPtr, sizeof(SeenString), sizeof(int64_t));
}

// ============================================================================
// HashMap<String, String> Runtime (SOA layout)
// ============================================================================

typedef struct {
    SeenString* keys;
    SeenString* values;
    uint8_t* states;
    int64_t capacity;
    int64_t length;
    int64_t tombstones;
} SeenHashMapStrStr;

SEEN_HASHMAP_DEFINE_ERASE(hashmap_erase_str_str, SeenHashMapStrStr, Map_hash_key)


void HashMap_free_str_str(void* mapPtr) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    if (!map) return;
    hashmap_destroy(map, map->keys, map->values, map->states, map->capacity,
        sizeof(SeenString), sizeof(SeenString), sizeof(SeenHashMapStrStr));
}

void* HashMap_new_str_str(void) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)hashmap_alloc_header(2, sizeof(SeenHashMapStrStr),
        "HashMap_new_str_str header");
    map->capacity = 16;
    map->keys = (SeenString*)hashmap_alloc_array(map, map->capacity,
        sizeof(SeenString), false, "HashMap_new_str_str keys");
    map->values = (SeenString*)hashmap_alloc_array(map, map->capacity,
        sizeof(SeenString), false, "HashMap_new_str_str values");
    map->states = hashmap_alloc_states(map, map->capacity, "HashMap_new_str_str states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

void* HashMap_new_str_str_with_capacity(int64_t capacity) {
    int64_t cap = 0, requested = 0;
    if (!hashmap_try_constructor_geometry(capacity, sizeof(SeenString),
        sizeof(SeenString), &cap, &requested))
        seen_oom_abort("HashMap capacity geometry", requested);
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)hashmap_alloc_header(2, sizeof(SeenHashMapStrStr),
        "HashMap_new_str_str_with_capacity header");
    map->capacity = cap;
    map->keys = (SeenString*)hashmap_alloc_array(map, cap, sizeof(SeenString),
        false, "HashMap_new_str_str_with_capacity keys");
    map->values = (SeenString*)hashmap_alloc_array(map, cap, sizeof(SeenString),
        false, "HashMap_new_str_str_with_capacity values");
    map->states = hashmap_alloc_states(map, cap, "HashMap_new_str_str_with_capacity states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

bool HashMap_insert_str_str(void* mapPtr, SeenString key, SeenString value) {
    int64_t requested = 0;
    int status = hashmap_try_put_raw_str_str(mapPtr, key, value, NULL, NULL, &requested);
    if (!status) seen_oom_abort("HashMap insert", requested);
    return status == 1;
}

int64_t HashMap_get_str_str(void* mapPtr, SeenString key) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return BTreeMap_make_none_str();
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) {
            return BTreeMap_make_some_str(map->values[idx]);
        }
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_getOrDefault_str_str(void* mapPtr, SeenString key, SeenString defaultValue) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return defaultValue;
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key))
            return map->values[idx];
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_getUnchecked_str_str(void* mapPtr, SeenString key) {
    SeenString empty = { 0, "" };
    return HashMap_getOrDefault_str_str(mapPtr, key, empty);
}

bool HashMap_containsKey_str_str(void* mapPtr, SeenString key) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return false;
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) return true;
        idx = (idx + 1) & mask;
    }
}

bool HashMap_containsValue_str_str(void* mapPtr, SeenString value) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1 && seen_string_bytes_equal(map->values[i], value)) {
            return true;
        }
    }
    return false;
}

int64_t HashMap_remove_str_str(void* mapPtr, SeenString key) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return BTreeMap_make_none_str();
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) {
            SeenString val = map->values[idx];
            if (seen_string_rc_active()) seen_str_release(map->keys[idx]);
            hashmap_erase_str_str(map, idx);
            return BTreeMap_make_some_str(val);
        }
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_removeOrDefault_str_str(void* mapPtr, SeenString key, SeenString defaultValue) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    uint64_t h = Map_hash_key(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return seen_string_rc_active() ? seen_str_take(defaultValue) : defaultValue;
        if (map->states[idx] == 1 && seen_string_bytes_equal(map->keys[idx], key)) {
            SeenString val = map->values[idx];
            if (seen_string_rc_active()) seen_str_release(map->keys[idx]);
            hashmap_erase_str_str(map, idx);
            return val;
        }
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_removeUnchecked_str_str(void* mapPtr, SeenString key) {
    SeenString empty = { 0, "" };
    return HashMap_removeOrDefault_str_str(mapPtr, key, empty);
}

SeenArray* HashMap_keys_str_str(void* mapPtr) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_str(array, map->keys[i]);
        }
    }
    return array;
}

SeenArray* HashMap_values_str_str(void* mapPtr) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_str(array, map->values[i]);
        }
    }
    return array;
}

int64_t HashMap_size_str_str(void* mapPtr) {
    SeenHashMapStrStr* map = (SeenHashMapStrStr*)mapPtr;
    return map->length;
}

void HashMap_clear_str_str(void* mapPtr) {
    hashmap_clear_owned(mapPtr, sizeof(SeenString), sizeof(SeenString));
}

// ============================================================================
// HashMap<Int, String> Runtime (SOA layout)
// ============================================================================

typedef struct {
    int64_t* keys;
    SeenString* values;
    uint8_t* states;
    int64_t capacity;
    int64_t length;
    int64_t tombstones;
} SeenHashMapIntStr;

SEEN_HASHMAP_DEFINE_ERASE(hashmap_erase_int_str, SeenHashMapIntStr, hashmap_hash_int)

/* Pool owner releases include occupied entry owners and the table.
 * The public six-field header remains 48 bytes. */
_Static_assert(sizeof(SeenHashMap) == POOL_OWNER_SLOT &&
               sizeof(SeenHashMapStr) == POOL_OWNER_SLOT &&
               sizeof(SeenHashMapStrStr) == POOL_OWNER_SLOT &&
               sizeof(SeenHashMapIntStr) == POOL_OWNER_SLOT,
               "HashMap headers fill one owner slot");

static void seen_pool_release_owner(void *object, unsigned kind) {
    static const size_t key_sizes[POOL_OWNER_CLASSES] = {
        sizeof(int64_t), sizeof(SeenString), sizeof(SeenString), sizeof(int64_t)
    };
    static const size_t value_sizes[POOL_OWNER_CLASSES] = {
        sizeof(int64_t), sizeof(int64_t), sizeof(SeenString), sizeof(SeenString)
    };
    /* The four header types share their first three fields and capacity. */
    SeenHashMap *map = (SeenHashMap *)object;
    if (kind >= POOL_OWNER_CLASSES || !map->states) return;
    hashmap_clear_owned(map, key_sizes[kind], value_sizes[kind]);
    hashmap_release_storage(map->keys, map->values, map->states,
        map->capacity, key_sizes[kind], value_sizes[kind]);
    map->keys = NULL;
    map->values = NULL;
    map->states = NULL;
    map->capacity = 0;
    map->length = 0;
}


void HashMap_free_int_str(void* mapPtr) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    if (!map) return;
    hashmap_destroy(map, map->keys, map->values, map->states, map->capacity,
        sizeof(int64_t), sizeof(SeenString), sizeof(SeenHashMapIntStr));
}

void* HashMap_new_int_str(void) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)hashmap_alloc_header(3, sizeof(SeenHashMapIntStr),
        "HashMap_new_int_str header");
    map->capacity = 16;
    map->keys = (int64_t*)hashmap_alloc_array(map, map->capacity,
        sizeof(int64_t), false, "HashMap_new_int_str keys");
    map->values = (SeenString*)hashmap_alloc_array(map, map->capacity,
        sizeof(SeenString), false, "HashMap_new_int_str values");
    map->states = hashmap_alloc_states(map, map->capacity, "HashMap_new_int_str states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

void* HashMap_new_int_str_with_capacity(int64_t capacity) {
    int64_t cap = 0, requested = 0;
    if (!hashmap_try_constructor_geometry(capacity, sizeof(int64_t),
        sizeof(SeenString), &cap, &requested))
        seen_oom_abort("HashMap capacity geometry", requested);
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)hashmap_alloc_header(3, sizeof(SeenHashMapIntStr),
        "HashMap_new_int_str_with_capacity header");
    map->capacity = cap;
    map->keys = (int64_t*)hashmap_alloc_array(map, cap, sizeof(int64_t),
        false, "HashMap_new_int_str_with_capacity keys");
    map->values = (SeenString*)hashmap_alloc_array(map, cap, sizeof(SeenString),
        false, "HashMap_new_int_str_with_capacity values");
    map->states = hashmap_alloc_states(map, cap, "HashMap_new_int_str_with_capacity states");
    map->length = 0;
    map->tombstones = 0;
    return map;
}

bool HashMap_insert_int_str(void* mapPtr, int64_t key, SeenString value) {
    int64_t requested = 0;
    int status = hashmap_try_put_raw_int_str(mapPtr, key, value, NULL, NULL, &requested);
    if (!status) seen_oom_abort("HashMap insert", requested);
    return status == 1;
}

int64_t HashMap_get_int_str(void* mapPtr, int64_t key) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return BTreeMap_make_none_str();
        if (map->states[idx] == 1 && map->keys[idx] == key) {
            return BTreeMap_make_some_str(map->values[idx]);
        }
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_getOrDefault_int_str(void* mapPtr, int64_t key, SeenString defaultValue) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return defaultValue;
        if (map->states[idx] == 1 && map->keys[idx] == key)
            return map->values[idx];
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_getUnchecked_int_str(void* mapPtr, int64_t key) {
    SeenString empty = { 0, "" };
    return HashMap_getOrDefault_int_str(mapPtr, key, empty);
}

bool HashMap_containsKey_int_str(void* mapPtr, int64_t key) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return false;
        if (map->states[idx] == 1 && map->keys[idx] == key) return true;
        idx = (idx + 1) & mask;
    }
}

bool HashMap_containsValue_int_str(void* mapPtr, SeenString value) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1 && seen_string_bytes_equal(map->values[i], value)) {
            return true;
        }
    }
    return false;
}

int64_t HashMap_remove_int_str(void* mapPtr, int64_t key) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return BTreeMap_make_none_str();
        if (map->states[idx] == 1 && map->keys[idx] == key) {
            SeenString val = map->values[idx];
            int64_t stored_key = map->keys[idx];
            hashmap_erase_int_str(map, idx);
            SeenHashMapCallbacks* callbacks = hashmap_callbacks(map);
            if (stored_key && callbacks->drop_key) callbacks->drop_key(stored_key);
            return BTreeMap_make_some_str(val);
        }
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_removeOrDefault_int_str(void* mapPtr, int64_t key, SeenString defaultValue) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    uint64_t h = hashmap_hash_int(key);
    int64_t mask = map->capacity - 1;
    int64_t idx = (int64_t)(h & (uint64_t)mask);
    while (1) {
        if (map->states[idx] == 0) return seen_string_rc_active() ? seen_str_take(defaultValue) : defaultValue;
        if (map->states[idx] == 1 && map->keys[idx] == key) {
            SeenString val = map->values[idx];
            int64_t stored_key = map->keys[idx];
            hashmap_erase_int_str(map, idx);
            SeenHashMapCallbacks* callbacks = hashmap_callbacks(map);
            if (stored_key && callbacks->drop_key) callbacks->drop_key(stored_key);
            return val;
        }
        idx = (idx + 1) & mask;
    }
}

SeenString HashMap_removeUnchecked_int_str(void* mapPtr, int64_t key) {
    SeenString empty = { 0, "" };
    return HashMap_removeOrDefault_int_str(mapPtr, key, empty);
}

SeenArray* HashMap_keys_int_str(void* mapPtr) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(int64_t));
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_i64(array, map->keys[i]);
        }
    }
    return array;
}

SeenArray* HashMap_values_int_str(void* mapPtr) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    SeenArray* array = seen_arr_new_str_ptr();
    for (int64_t i = 0; i < map->capacity; i++) {
        if (map->states[i] == 1) {
            seen_arr_push_str(array, map->values[i]);
        }
    }
    return array;
}

int64_t HashMap_size_int_str(void* mapPtr) {
    SeenHashMapIntStr* map = (SeenHashMapIntStr*)mapPtr;
    return map->length;
}

void HashMap_clear_int_str(void* mapPtr) {
    hashmap_clear_owned(mapPtr, sizeof(int64_t), sizeof(SeenString));
}


/* Map fallibility: keep all old buffers until all three replacements exist.
 * No entry, header field, retained String count or length is published on an
 * allocation failure. Storage follows the header's region and is invisible
 * to allocation observers, exactly like ordinary HashMap storage. */
static bool hashmap_int_eq(int64_t left, int64_t right) { return left == right; }
static inline int64_t hashmap_max_entries(int64_t capacity) {
    return (capacity / 10) * 7 + ((capacity % 10) * 7) / 10;
}
static bool hashmap_try_geometry(int64_t entries, int64_t capacity,
    size_t key_size, size_t value_size, int64_t* next, int64_t* requested) {
    SEEN_ALLOCATOR_SCOPE();
    if (entries < 0 || capacity < 0) goto invalid;
    int64_t n = capacity < 16 ? 16 : capacity;
    while (entries > hashmap_max_entries(n)) {
        if (n > INT64_MAX / 2) goto invalid;
        n *= 2;
    }
    size_t per_entry = key_size + value_size + sizeof(uint8_t);
    if (n > (INT64_MAX - (int64_t)sizeof(SeenHashMapCallbacks)) /
        (int64_t)per_entry) goto invalid;
    *next = n;
    *requested = n * (int64_t)per_entry + sizeof(SeenHashMapCallbacks);
    return true;
invalid:
    g_seen_memory_allocation_failures++;
    *requested = INT64_MAX;
    return false;
}
static void* hashmap_try_array(const void* owner, int64_t count,
    int64_t element_size, bool zero) {
    seen_allocation_observer_nested++;
    void* result = zero ? seen_container_try_calloc(owner, count, element_size)
                        : seen_container_try_alloc(owner, count * element_size);
    seen_allocation_observer_nested--;
    return result;
}
static bool hashmap_keep_i64(const void* owner, int64_t input,
    int64_t* output, int64_t* requested) {
    (void)owner; (void)requested;
    *output = input;
    return true;
}
static void hashmap_drop_i64(int64_t value, SeenMapDrop drop) {
    if (drop) drop(value);
}
static bool hashmap_keep_str(const void* owner, SeenString input,
    SeenString* output, int64_t* requested) {
    return seen_container_try_keep_string(owner, input, output, requested);
}
static void hashmap_drop_str(SeenString value, SeenMapDrop drop) {
    (void)drop;
    if (seen_string_rc_active()) seen_str_release(value);
}

static void hashmap_discard_i64(int64_t value, SeenMapDrop drop) {
    if (drop) drop(value);
}
static void hashmap_discard_str(SeenString value, SeenMapDrop drop) {
    (void)value; (void)drop;
}

/* Capacity constructors reserve buckets, not the later entry-count budget.
 * Validate the complete geometry before touching pool or routed storage. */
/* `entries` is how many entries the map must hold without growing
 * (HashMap(n), withCapacity(n), Rust's with_capacity): the table is the
 * smallest power of two whose load limit admits them, so filling a presized
 * map never rehashes (0.24 WP-5; rehashing at 70% doubled peak memory). */
static bool hashmap_try_constructor_geometry(int64_t entries, size_t key_size,
    size_t value_size, int64_t* capacity, int64_t* requested) {
    int64_t next = 16;
    while (hashmap_max_entries(next) < entries) {
        if (next > INT64_MAX / 2) goto invalid;
        next *= 2;
    }
    int64_t per_bucket = (int64_t)(key_size + value_size + 1);
    int64_t overhead = POOL_OWNER_SLOT + sizeof(SeenHashMapCallbacks);
    if (next > (INT64_MAX - overhead) / per_bucket) goto invalid;
    *capacity = next;
    *requested = next * per_bucket + overhead;
    return true;
invalid:
    g_seen_memory_allocation_failures++;
    *requested = INT64_MAX;
    return false;
}

/* Reserve the complete Result/error representation before speculative table
 * storage. A regional rollback cannot reclaim bump bytes, so constructing Err
 * after a denied allocation can itself exceed the same budget. The prebuilt
 * envelope also becomes Ok in place without another allocation on success. */
static int64_t hashmap_result_error(int64_t result_word, int64_t requested) {
    SeenResult* result = (SeenResult*)result_word;
    SeenAllocError* error = ((SeenAllocError**)result->errStorage->data)[0];
    error->requestedBytes = requested;
    error->limitBytes = seen_memory_limit_bytes();
    error->usedBytes = seen_memory_used_bytes();
    return result_word;
}
static int64_t hashmap_result_success(int64_t result_word, void* map) {
    SeenResult* result = (SeenResult*)result_word;
    SeenArray* occupied = result->errStorage;
    SeenAllocError* error = ((SeenAllocError**)occupied->data)[0];
    seen_str_release(error->message);
    seen_runtime_free_budgeted(error, sizeof(*error));
    ((void**)occupied->data)[0] = map;
    result->errStorage = result->okStorage;
    result->okStorage = occupied;
    result->isOk = true;
    return result_word;
}

#define SEEN_HASHMAP_DEFINE_TRY_NEW(SUFFIX, TYPE, KEY, VALUE, KIND)              \
int64_t HashMap_tryWithCapacity##SUFFIX(int64_t buckets) {                    \
    int64_t capacity = 0, requested = 0;                                     \
    if (!hashmap_try_constructor_geometry(buckets, sizeof(KEY),              \
        sizeof(VALUE), &capacity, &requested))                               \
        return seen_result_err_alloc(requested);                            \
    int64_t envelope = seen_result_err_alloc(requested);                    \
    TYPE* map = seen_route_target_tls                                       \
        ? hashmap_try_array(NULL, 1, sizeof(TYPE), true)                      \
        : seen_pool_try_alloc_owner(KIND);                                  \
    if (!map) return hashmap_result_error(envelope, requested);                       \
    memset(map, 0, sizeof(*map));                                            \
    map->capacity = capacity;                                               \
    map->keys = hashmap_try_array(map, capacity, sizeof(KEY), false);         \
    if (!map->keys) goto rollback;                                           \
    map->values = hashmap_try_array(map, capacity, sizeof(VALUE), false);     \
    if (!map->values) goto rollback;                                         \
    uint8_t* states = hashmap_try_array(map,                                 \
        capacity + sizeof(SeenHashMapCallbacks), 1, true);                    \
    if (!states) goto rollback;                                             \
    map->states = states + sizeof(SeenHashMapCallbacks);                     \
    return hashmap_result_success(envelope, map);                                 \
rollback:                                                                   \
    if (map->keys) seen_runtime_free_budgeted(map->keys,                     \
        capacity * (int64_t)sizeof(KEY));                                    \
    if (map->values) seen_runtime_free_budgeted(map->values,                 \
        capacity * (int64_t)sizeof(VALUE));                                  \
    memset(map, 0, sizeof(*map));                                            \
    seen_pool_free(map, POOL_OWNER_SLOT);                                   \
    return hashmap_result_error(envelope, requested);                                \
}
SEEN_HASHMAP_DEFINE_TRY_NEW(, SeenHashMap, int64_t, int64_t, 0)
SEEN_HASHMAP_DEFINE_TRY_NEW(_str, SeenHashMapStr, SeenString, int64_t, 1)
SEEN_HASHMAP_DEFINE_TRY_NEW(_str_str, SeenHashMapStrStr, SeenString, SeenString, 2)
SEEN_HASHMAP_DEFINE_TRY_NEW(_int_str, SeenHashMapIntStr, int64_t, SeenString, 3)
#undef SEEN_HASHMAP_DEFINE_TRY_NEW

#define SEEN_HASHMAP_DEFINE_TRY(SUFFIX, TYPE, KEY, VALUE, HASH, EQUAL, KOWN, VOWN) \
static bool hashmap_try_resize##SUFFIX(TYPE* map, int64_t capacity,             \
    int64_t* requested) {                                                     \
    if (capacity <= map->capacity) return true;                                \
    *requested = capacity * (int64_t)(sizeof(KEY) + sizeof(VALUE) + 1) +       \
        sizeof(SeenHashMapCallbacks);                                         \
    KEY* keys = (KEY*)hashmap_try_array(map, capacity, sizeof(KEY), false);     \
    VALUE* values = NULL;                                                     \
    uint8_t* states = NULL;                                                   \
    if (!keys) return false;                                                  \
    values = (VALUE*)hashmap_try_array(map, capacity, sizeof(VALUE), false);    \
    if (!values) goto rollback;                                               \
    states = (uint8_t*)hashmap_try_array(map, capacity +                      \
        sizeof(SeenHashMapCallbacks), 1, true);                               \
    if (!states) goto rollback;                                               \
    memcpy(states, hashmap_callbacks(map), sizeof(SeenHashMapCallbacks));       \
    states += sizeof(SeenHashMapCallbacks);                                    \
    for (int64_t i = 0; i < map->capacity; i++) {                              \
        if (map->states[i] != 1) continue;                                    \
        int64_t j = (int64_t)(HASH(map->keys[i]) & (uint64_t)(capacity - 1));  \
        while (states[j]) j = (j + 1) & (capacity - 1);                       \
        keys[j] = map->keys[i];                                               \
        values[j] = map->values[i];                                           \
        states[j] = 1;                                                       \
    }                                                                         \
    hashmap_release_storage(map->keys, map->values, map->states,               \
        map->capacity, sizeof(KEY), sizeof(VALUE));                           \
    map->keys = keys; map->values = values; map->states = states;              \
    map->capacity = capacity; map->tombstones = 0;                            \
    return true;                                                             \
rollback:                                                                    \
    seen_runtime_free_budgeted(keys, capacity * (int64_t)sizeof(KEY));         \
    if (values) seen_runtime_free_budgeted(values,                            \
        capacity * (int64_t)sizeof(VALUE));                                   \
    (void)requested;                                                         \
    return false;                                                            \
}                                                                             \
int64_t HashMap_tryReserve##SUFFIX(void* pointer, int64_t entries) {            \
    TYPE* map = (TYPE*)pointer;                                               \
    int64_t envelope = seen_result_err_alloc(1);                              \
    int64_t next = 0, requested = 0;                                          \
    if (!map || !hashmap_try_geometry(entries, map->capacity,                  \
        sizeof(KEY), sizeof(VALUE), &next, &requested) ||                      \
        !hashmap_try_resize##SUFFIX(map, next, &requested)) {                  \
        return hashmap_result_error(envelope, requested);                    \
    }                                                                         \
    return hashmap_result_success(envelope, &seen_unit_singleton);                                            \
}                                                                             \
static int hashmap_try_put_raw##SUFFIX(void* pointer, KEY key, VALUE value,    \
    SeenMapDrop drop_key, SeenMapDrop drop_value, int64_t* requested) {        \
    TYPE* map = (TYPE*)pointer;                                               \
    if (!map) goto failed_inputs;                                            \
    SeenHashMapCallbacks callbacks = *hashmap_callbacks(map);                 \
    if (!drop_key) drop_key = callbacks.drop_key;                             \
    if (!drop_value) drop_value = callbacks.drop_value;                       \
    int64_t index = (int64_t)(HASH(key) & (uint64_t)(map->capacity - 1));      \
    while (map->states[index]) {                                             \
        if (map->states[index] == 1 && EQUAL(map->keys[index], key)) {         \
            VALUE kept;                                                      \
            if (!hashmap_keep_##VOWN(map, value, &kept, requested))            \
                goto failed_inputs;                                         \
            VALUE previous = map->values[index];                             \
            map->values[index] = kept;                                       \
            HashMap_setDropCallbacks(map, drop_key, drop_value);               \
            hashmap_drop_##VOWN(previous, drop_value);                                       \
            /* A redundant owned key was consumed, not stored. */            \
            hashmap_discard_##KOWN(key, drop_key);                               \
            return 2;                                                        \
        }                                                                     \
        index = (index + 1) & (map->capacity - 1);                            \
    }                                                                         \
    if (map->length < hashmap_max_entries(map->capacity)) {                   \
        /* Room under the load limit: the probe already found the slot, so \
         * no geometry check, resize or second probe (0.24 WP-5). */        \
        KEY kept_key; VALUE kept_value;                                     \
        if (!hashmap_keep_##KOWN(map, key, &kept_key, requested))              \
            goto failed_inputs;                                              \
        if (!hashmap_keep_##VOWN(map, value, &kept_value, requested)) {         \
            hashmap_drop_##KOWN(kept_key, NULL);                              \
            goto failed_inputs;                                              \
        }                                                                     \
        HashMap_setDropCallbacks(map, drop_key, drop_value);                   \
        map->keys[index] = kept_key; map->values[index] = kept_value;         \
        map->states[index] = 1; map->length++;                                \
        return 1;                                                            \
    }                                                                         \
    int64_t next = 0;                                                        \
    if (map->length == INT64_MAX || !hashmap_try_geometry(map->length + 1,     \
        map->capacity, sizeof(KEY), sizeof(VALUE), &next, requested))           \
        goto failed_inputs;                                                  \
    KEY kept_key; VALUE kept_value;                                         \
    if (!hashmap_keep_##KOWN(map, key, &kept_key, requested))                  \
        goto failed_inputs;                                                  \
    if (!hashmap_keep_##VOWN(map, value, &kept_value, requested)) {             \
        /* i64 values merely transferred; no extra owner was acquired. */    \
        hashmap_drop_##KOWN(kept_key, NULL);                                  \
        goto failed_inputs;                                                  \
    }                                                                         \
    if (!hashmap_try_resize##SUFFIX(map, next, requested)) {                   \
        hashmap_drop_##KOWN(kept_key, NULL);                                  \
        hashmap_drop_##VOWN(kept_value, NULL);                                \
        goto failed_inputs;                                                  \
    }                                                                         \
    index = (int64_t)(HASH(key) & (uint64_t)(map->capacity - 1));              \
    while (map->states[index]) index = (index + 1) & (map->capacity - 1);      \
    HashMap_setDropCallbacks(map, drop_key, drop_value);                       \
    map->keys[index] = kept_key; map->values[index] = kept_value;             \
    map->states[index] = 1; map->length++;                                    \
    return 1;                                                                \
failed_inputs:                                                               \
    /* Only opaque owned values have callbacks. Strings were lent by value; \
     * any speculative retained copies were released above. */               \
    hashmap_discard_##VOWN(value, drop_value);                                   \
    hashmap_discard_##KOWN(key, drop_key);                                       \
    return 0;                                                                \
}                                                                             \
void HashMap_putOwned##SUFFIX(void* pointer, KEY key, VALUE value,             \
    SeenMapDrop drop_key, SeenMapDrop drop_value) {                            \
    int64_t requested = 0;                                                    \
    if (!hashmap_try_put_raw##SUFFIX(pointer, key, value, drop_key,            \
        drop_value, &requested)) seen_oom_abort("Map.put", requested);          \
}                                                                             \
int64_t HashMap_tryPut##SUFFIX(void* pointer, KEY key, VALUE value,             \
    SeenMapDrop drop_key, SeenMapDrop drop_value) {                            \
    int64_t envelope = seen_result_err_alloc(1);                              \
    int64_t requested = 0;                                                    \
    if (!hashmap_try_put_raw##SUFFIX(pointer, key, value, drop_key,            \
        drop_value, &requested)) {                                           \
        return hashmap_result_error(envelope, requested);                    \
    }                                                                         \
    return hashmap_result_success(envelope, &seen_unit_singleton);                                            \
}

SEEN_HASHMAP_DEFINE_TRY(, SeenHashMap, int64_t, int64_t,
    hashmap_hash_int, hashmap_int_eq, i64, i64)
SEEN_HASHMAP_DEFINE_TRY(_str, SeenHashMapStr, SeenString, int64_t,
    Map_hash_key, seen_string_bytes_equal, str, i64)
SEEN_HASHMAP_DEFINE_TRY(_str_str, SeenHashMapStrStr, SeenString, SeenString,
    Map_hash_key, seen_string_bytes_equal, str, str)
SEEN_HASHMAP_DEFINE_TRY(_int_str, SeenHashMapIntStr, int64_t, SeenString,
    hashmap_hash_int, hashmap_int_eq, i64, str)
#undef SEEN_HASHMAP_DEFINE_TRY

/* Public HashMap helper methods share the native table's hash/slot authority.
 * Slot arguments are validated hints, not permission to forge occupancy or
 * bypass owned replacement. A mutation can grow/rehash after validation. */
static _Noreturn void hashmap_helper_fail(const char* message) {
    fprintf(stderr, "PANIC: %s\n", message);
    abort();
}
#define SEEN_HASHMAP_DEFINE_HELPERS(SUFFIX, TYPE, KEY, VALUE, HASH, EQUAL, ERASE, KOWN, VOWN) \
static TYPE* hashmap_helper_map##SUFFIX(void* pointer) {                      \
    TYPE* map = (TYPE*)pointer;                                              \
    if (!map || !map->states || map->capacity < 16 ||                         \
        (map->capacity & (map->capacity - 1)))                               \
        hashmap_helper_fail("HashMap helper requires a live native map");              \
    return map;                                                              \
}                                                                            \
int64_t seen_hashmap_native_hashKey##SUFFIX(void* pointer, KEY key) {                     \
    (void)hashmap_helper_map##SUFFIX(pointer);                                \
    return (int64_t)HASH(key);                                               \
}                                                                            \
int64_t seen_hashmap_native_bucketIndex##SUFFIX(void* pointer, int64_t hash) {             \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    return (int64_t)((uint64_t)hash & (uint64_t)(map->capacity - 1));          \
}                                                                            \
bool seen_hashmap_native_keysEqual##SUFFIX(void* pointer, KEY left, KEY right) {          \
    (void)hashmap_helper_map##SUFFIX(pointer);                                \
    return EQUAL(left, right);                                               \
}                                                                            \
int64_t seen_hashmap_native_findEntryIndex##SUFFIX(void* pointer, KEY key) {               \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    int64_t mask = map->capacity - 1;                                        \
    int64_t index = (int64_t)(HASH(key) & (uint64_t)mask);                    \
    for (int64_t probe = 0; probe < map->capacity; ++probe) {                 \
        if (!map->states[index]) return -1;                                 \
        if (EQUAL(map->keys[index], key)) return index;                      \
        index = (index + 1) & mask;                                         \
    }                                                                        \
    hashmap_helper_fail("HashMap helper found invalid full occupancy");                \
    return -1;                                                               \
}                                                                            \
void seen_hashmap_native_initializeBuckets##SUFFIX(void* pointer) {                       \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    if (map->length) hashmap_helper_fail("HashMap.initializeBuckets requires empty map"); \
    memset(map->states, 0, (size_t)map->capacity);                            \
    map->tombstones = 0;                                                     \
}                                                                            \
void seen_hashmap_native_markRemoved##SUFFIX(void* pointer, int64_t index) {              \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    if (index < 0 || index >= map->capacity || map->states[index] != 1)       \
        hashmap_helper_fail("HashMap.markRemoved requires an occupied native slot");   \
    KEY key = map->keys[index]; VALUE value = map->values[index];            \
    SeenHashMapCallbacks callbacks = *hashmap_callbacks(map);                \
    ERASE(map, index);                                                       \
    /* Occupancy is committed before invoking arbitrary payload cleanup. */  \
    hashmap_drop_##KOWN(key, callbacks.drop_key);                            \
    hashmap_drop_##VOWN(value, callbacks.drop_value);                        \
}                                                                            \
static bool hashmap_helper_resize##SUFFIX(TYPE* map, int64_t* requested) {   \
    int64_t next = 0;                                                        \
    return hashmap_try_geometry(map->capacity, map->capacity, sizeof(KEY),   \
        sizeof(VALUE), &next, requested) &&                                  \
        hashmap_try_resize##SUFFIX(map, next, requested);                    \
}                                                                            \
int64_t seen_hashmap_native_tryResize##SUFFIX(void* pointer) {                            \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    int64_t envelope = seen_result_err_alloc(1);                             \
    int64_t requested = 0;                                                   \
    if (!hashmap_helper_resize##SUFFIX(map, &requested)) {                   \
        return hashmap_result_error(envelope, requested);                   \
    }                                                                       \
    return hashmap_result_success(envelope, &seen_unit_singleton);                                           \
}                                                                            \
void seen_hashmap_native_resize##SUFFIX(void* pointer) {                                 \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    int64_t requested = 0;                                                   \
    if (!hashmap_helper_resize##SUFFIX(map, &requested))                     \
        seen_oom_abort("HashMap.resize", requested);                         \
}                                                                            \
void seen_hashmap_native_reserve##SUFFIX(void* pointer, int64_t entries) {                \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    int64_t next = 0, requested = 0;                                         \
    if (!hashmap_try_geometry(entries, map->capacity, sizeof(KEY),           \
        sizeof(VALUE), &next, &requested) ||                                 \
        !hashmap_try_resize##SUFFIX(map, next, &requested))                   \
        seen_oom_abort("HashMap.reserve", requested);                        \
}                                                                            \
void seen_hashmap_native_insertWithHash##SUFFIX(void* pointer, KEY key, VALUE value,      \
    int64_t hash) {                                                          \
    (void)hashmap_helper_map##SUFFIX(pointer);                                \
    if ((uint64_t)hash != HASH(key))                                         \
        hashmap_helper_fail("HashMap.insertWithHash requires the native key hash");    \
    HashMap_putOwned##SUFFIX(pointer, key, value, NULL, NULL);                \
}                                                                            \
void seen_hashmap_native_writeEntry##SUFFIX(void* pointer, int64_t index, KEY key,        \
    VALUE value, int64_t hash) {                                             \
    TYPE* map = hashmap_helper_map##SUFFIX(pointer);                          \
    if ((uint64_t)hash != HASH(key))                                         \
        hashmap_helper_fail("HashMap.writeEntry requires the native key hash");        \
    int64_t expected = (int64_t)(HASH(key) & (uint64_t)(map->capacity - 1));   \
    for (int64_t probe = 0; probe < map->capacity; ++probe) {                 \
        if (!map->states[expected] || EQUAL(map->keys[expected], key)) break; \
        expected = (expected + 1) & (map->capacity - 1);                      \
    }                                                                        \
    if (index != expected)                                                  \
        hashmap_helper_fail("HashMap.writeEntry requires the native insertion slot"); \
    HashMap_putOwned##SUFFIX(pointer, key, value, NULL, NULL);                \
}
SEEN_HASHMAP_DEFINE_HELPERS(, SeenHashMap, int64_t, int64_t,
    hashmap_hash_int, hashmap_int_eq, hashmap_erase_int_int, i64, i64)
SEEN_HASHMAP_DEFINE_HELPERS(_str, SeenHashMapStr, SeenString, int64_t,
    Map_hash_key, seen_string_bytes_equal, hashmap_erase_str_int, str, i64)
SEEN_HASHMAP_DEFINE_HELPERS(_str_str, SeenHashMapStrStr, SeenString, SeenString,
    Map_hash_key, seen_string_bytes_equal, hashmap_erase_str_str, str, str)
SEEN_HASHMAP_DEFINE_HELPERS(_int_str, SeenHashMapIntStr, int64_t, SeenString,
    hashmap_hash_int, hashmap_int_eq, hashmap_erase_int_str, i64, str)
#undef SEEN_HASHMAP_DEFINE_HELPERS

// ============================================================================
// LinkedList<Int> Runtime - Doubly linked list
// Layout: { LLNode* head, LLNode* tail, int64_t length }
// ============================================================================

typedef struct LLNode {
    int64_t value;
    struct LLNode* prev;
    struct LLNode* next;
} LLNode;

typedef struct {
    LLNode* head;
    LLNode* tail;
    int64_t length;
} SeenLinkedList;

void* LinkedList_new(void) {
    SeenLinkedList* ll = (SeenLinkedList*)seen_container_try_calloc(NULL,
        1, sizeof(SeenLinkedList));
    if (!ll) return NULL;
    return ll;
}

void LinkedList_pushFront(void* llPtr, int64_t value) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    LLNode* node = (LLNode*)seen_container_try_alloc(ll, sizeof(LLNode));
    if (!node) seen_oom_abort("LinkedList node", sizeof(LLNode));
    node->value = value;
    node->prev = NULL;
    node->next = ll->head;
    if (ll->head) ll->head->prev = node;
    ll->head = node;
    if (!ll->tail) ll->tail = node;
    ll->length++;
}

void LinkedList_pushBack(void* llPtr, int64_t value) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    LLNode* node = (LLNode*)seen_container_try_alloc(ll, sizeof(LLNode));
    if (!node) seen_oom_abort("LinkedList node", sizeof(LLNode));
    node->value = value;
    node->prev = ll->tail;
    node->next = NULL;
    if (ll->tail) ll->tail->next = node;
    ll->tail = node;
    if (!ll->head) ll->head = node;
    ll->length++;
}

int64_t LinkedList_popFront(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    if (!ll->head) return BTreeMap_make_none();
    LLNode* node = ll->head;
    int64_t val = node->value;
    ll->head = node->next;
    if (ll->head) ll->head->prev = NULL;
    else ll->tail = NULL;
    ll->length--;
    seen_runtime_free_budgeted(node, sizeof(LLNode));
    return BTreeMap_make_some(val);
}

int64_t LinkedList_popBack(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    if (!ll->tail) return BTreeMap_make_none();
    LLNode* node = ll->tail;
    int64_t val = node->value;
    ll->tail = node->prev;
    if (ll->tail) ll->tail->next = NULL;
    else ll->head = NULL;
    ll->length--;
    seen_runtime_free_budgeted(node, sizeof(LLNode));
    return BTreeMap_make_some(val);
}

int64_t LinkedList_peekFront(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    if (!ll->head) return BTreeMap_make_none();
    return BTreeMap_make_some(ll->head->value);
}

int64_t LinkedList_peekBack(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    if (!ll->tail) return BTreeMap_make_none();
    return BTreeMap_make_some(ll->tail->value);
}

int64_t LinkedList_size(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    return ll->length;
}

bool LinkedList_isEmpty(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    return ll->length == 0;
}

void LinkedList_removeNode(void* llPtr, void* nodePtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    LLNode* node = (LLNode*)nodePtr;
    if (node->prev) node->prev->next = node->next;
    else ll->head = node->next;
    if (node->next) node->next->prev = node->prev;
    else ll->tail = node->prev;
    ll->length--;
    seen_runtime_free_budgeted(node, sizeof(LLNode));
}

void LinkedList_clear(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    LLNode* cur = ll->head;
    while (cur) {
        LLNode* next = cur->next;
        seen_runtime_free_budgeted(cur, sizeof(LLNode));
        cur = next;
    }
    ll->head = NULL;
    ll->tail = NULL;
    ll->length = 0;
}

/* Destroy a LinkedList: every node, then the header. A no-op for a list in
 * a routed region (the region releases it). */
void LinkedList_free(void* llPtr) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    if (!ll || seen_container_in_region(ll)) return;
    LinkedList_clear(ll);
    seen_runtime_free_budgeted(ll, (int64_t)sizeof(SeenLinkedList));
}

// ============================================================================
// LinkedList<String> Runtime
// ============================================================================

typedef struct LLNodeStr {
    SeenString value;
    struct LLNodeStr* prev;
    struct LLNodeStr* next;
} LLNodeStr;

typedef struct {
    LLNodeStr* head;
    LLNodeStr* tail;
    int64_t length;
} SeenLinkedListStr;

void* LinkedList_new_str(void) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)seen_container_try_calloc(NULL,
        1, sizeof(SeenLinkedListStr));
    return ll;
}

void LinkedList_pushFront_str(void* llPtr, SeenString value) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    LLNodeStr* node = (LLNodeStr*)seen_container_try_alloc(ll, sizeof(LLNodeStr));
    if (!node) seen_oom_abort("LinkedList<String> node", sizeof(LLNodeStr));
    SeenString kept;
    int64_t requested = 0;
    if (!seen_container_try_keep_string(ll, value, &kept, &requested))
        seen_oom_abort("LinkedList String copy", requested);
    node->value = kept;
    node->prev = NULL;
    node->next = ll->head;
    if (ll->head) ll->head->prev = node;
    ll->head = node;
    if (!ll->tail) ll->tail = node;
    ll->length++;
}

void LinkedList_pushBack_str(void* llPtr, SeenString value) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    LLNodeStr* node = (LLNodeStr*)seen_container_try_alloc(ll, sizeof(LLNodeStr));
    if (!node) seen_oom_abort("LinkedList<String> node", sizeof(LLNodeStr));
    SeenString kept;
    int64_t requested = 0;
    if (!seen_container_try_keep_string(ll, value, &kept, &requested))
        seen_oom_abort("LinkedList String copy", requested);
    node->value = kept;
    node->prev = ll->tail;
    node->next = NULL;
    if (ll->tail) ll->tail->next = node;
    ll->tail = node;
    if (!ll->head) ll->head = node;
    ll->length++;
}

int64_t LinkedList_popFront_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    if (!ll->head) return BTreeMap_make_none_str();
    LLNodeStr* node = ll->head;
    SeenString val = node->value;
    ll->head = node->next;
    if (ll->head) ll->head->prev = NULL;
    else ll->tail = NULL;
    ll->length--;
    seen_runtime_free_budgeted(node, sizeof(LLNodeStr));
    return BTreeMap_make_some_str(val);
}

int64_t LinkedList_popBack_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    if (!ll->tail) return BTreeMap_make_none_str();
    LLNodeStr* node = ll->tail;
    SeenString val = node->value;
    ll->tail = node->prev;
    if (ll->tail) ll->tail->next = NULL;
    else ll->head = NULL;
    ll->length--;
    seen_runtime_free_budgeted(node, sizeof(LLNodeStr));
    return BTreeMap_make_some_str(val);
}

int64_t LinkedList_peekFront_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    if (!ll->head) return BTreeMap_make_none_str();
    return BTreeMap_make_some_str(ll->head->value);
}

int64_t LinkedList_peekBack_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    if (!ll->tail) return BTreeMap_make_none_str();
    return BTreeMap_make_some_str(ll->tail->value);
}

int64_t LinkedList_size_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    return ll->length;
}

bool LinkedList_isEmpty_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    return ll->length == 0;
}

void LinkedList_clear_str(void* llPtr);

void LinkedList_free_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    if (!ll) return;
    LinkedList_clear_str(ll);
    if (!seen_container_in_region(ll))
        seen_runtime_free_budgeted(ll, (int64_t)sizeof(SeenLinkedListStr));
}

void LinkedList_clear_str(void* llPtr) {
    SeenLinkedListStr* ll = (SeenLinkedListStr*)llPtr;
    if (!ll) return;
    LLNodeStr* cur = ll->head;
    ll->head = NULL;
    ll->tail = NULL;
    ll->length = 0;
    while (cur) {
        LLNodeStr* next = cur->next;
        if (seen_string_rc_active()) seen_str_release(cur->value);
        cur->value = seen_str_make(NULL, 0);
        seen_runtime_free_budgeted(cur, sizeof(LLNodeStr));
        cur = next;
    }
    ll->head = NULL;
    ll->tail = NULL;
    ll->length = 0;
}

// ============================================================================
// Thread Sleep / Yield
// ============================================================================

// Sleep the current thread for `ms` milliseconds.
void __ThreadSleep(int64_t ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

// ============================================================================
// Async Runtime Support
// ============================================================================

// Yield the current thread to the OS scheduler.
// Used by the async runtime to avoid busy-waiting when no tasks are ready.
void __thread_yield(void) {
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

// __ThreadYield is the Seen-facing name; __thread_yield is the legacy internal name.
void __ThreadYield(void) {
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

// Return an opaque thread ID for the current thread.
int64_t __ThreadCurrent(void) {
#ifdef _WIN32
    return (int64_t)GetCurrentThreadId();
#else
    return (int64_t)(uintptr_t)pthread_self();
#endif
}

// ============================================================================
// Raw Thread Create / Join (low-level, for internal compiler use)
// ============================================================================

typedef struct {
    int64_t (*fn)(int64_t);
    int64_t arg;
} SeenThreadArg;

// FEL-3116: thread-local globals. Each module with unsynchronised mutable
// globals registers one initializer from a process constructor; every thread
// the runtime starts runs them before user code, so its copies start from the
// globals' initializers. Registration happens before main, single-threaded.
#define SEEN_THREAD_INITIALIZERS_MAX 4096
static void (*seen_thread_initializers[SEEN_THREAD_INITIALIZERS_MAX])(void);
static int64_t seen_thread_initializer_count = 0;

void seen_register_thread_initializer(void (*initializer)(void)) {
    if (!initializer) return;
    if (seen_thread_initializer_count >= SEEN_THREAD_INITIALIZERS_MAX) {
        fprintf(stderr, "seen: too many thread-local global initializers\n");
        abort();
    }
    seen_thread_initializers[seen_thread_initializer_count++] = initializer;
}

void seen_run_thread_initializers(void) {
    for (int64_t i = 0; i < seen_thread_initializer_count; i++) {
        seen_thread_initializers[i]();
    }
}

static void* seen_thread_runner(void* raw) {
    SeenThreadArg* a = (SeenThreadArg*)raw;
    seen_run_thread_initializers();
    a->fn(a->arg);
    seen_runtime_free_budgeted(a, sizeof(SeenThreadArg));
    return NULL;
}

// Create a new thread that calls fn(arg). Returns opaque thread handle, or 0 on failure.
// fn_ptr is cast from an int64_t function pointer (unsafe, for internal use only).
int64_t __RawThreadCreate(int64_t fn_ptr, int64_t arg) {
    pthread_t* t = (pthread_t*)seen_try_malloc(sizeof(pthread_t));
    if (!t) return 0;
    SeenThreadArg* a = (SeenThreadArg*)seen_try_malloc(sizeof(SeenThreadArg));
    if (!a) {
        seen_runtime_free_budgeted(t, sizeof(pthread_t));
        return 0;
    }
    a->fn = (int64_t (*)(int64_t))fn_ptr;
    a->arg = arg;
    if (pthread_create(t, NULL, seen_thread_runner, a) != 0) {
        seen_runtime_free_budgeted(t, sizeof(pthread_t));
        seen_runtime_free_budgeted(a, sizeof(SeenThreadArg));
        return 0;
    }
    return (int64_t)(uintptr_t)t;
}

// Join (wait for) a thread created by __RawThreadCreate. Returns 0.
int64_t __RawThreadJoin(int64_t handle) {
    pthread_t* t = (pthread_t*)(uintptr_t)handle;
    pthread_join(*t, NULL);
    seen_runtime_free_budgeted(t, sizeof(pthread_t));
    return 0;
}

// Abort the program with an error message.
// Used by Future.block() and other runtime code when an unrecoverable error occurs.
// Takes a SeenString (len + data pointer) since Seen String = %SeenString struct.
void __panic(int64_t len, char* data) {
    fprintf(stderr, "PANIC: %.*s\n", (int)len, data);
#if !defined(_WIN32) && !defined(__ANDROID__)
    // Print stack trace (backtrace not available on Windows/mingw)
    seen_runtime_release_backtrace_reserve();
    void* bt_buf[64];
    int bt_size = backtrace(bt_buf, 64);
    if (bt_size > 0) {
        fprintf(stderr, "\nStack trace:\n");
        backtrace_symbols_fd(bt_buf, bt_size, 2);  // fd 2 = stderr
    }
#endif
    abort();
}

// ---------- LLVM Coroutine Frame Wrappers ----------
//
// LLVM switched-resume coroutine frame layout (stable since LLVM 5):
//   [0..8)   resume function pointer (NULL at final suspend = done)
//   [8..16)  destroy function pointer
//   [16..)   promise area (user-defined return value storage)
//
// These C wrappers are safe for operations that only READ memory (done, promise).
// For operations that CALL function pointers (resume, destroy), use the LLVM
// intrinsics instead — coroutine lowering uses `fastcc` calling convention,
// so C wrappers would call with the wrong convention and crash.
//
// Seen code uses `llvm_coro_resume`/`llvm_coro_destroy` which the codegen
// maps to `@llvm.coro.resume`/`@llvm.coro.destroy` LLVM intrinsics.

int64_t seen_coro_done(void *handle) {
    void **frame = (void **)handle;
    return frame[0] == NULL ? 1 : 0;
}

void *seen_coro_promise(void *handle) {
    return (void *)((char *)handle + 16);
}

// Extract i64 return value from coroutine promise frame (offset 16)
// Safe: coroutine has finished (done check passed) but NOT yet destroyed.
int64_t __seen_promise_load_i64(void *handle) {
    int64_t value;
    memcpy(&value, (char *)handle + 16, 8);
    return value;
}

// Extract double (Float) return value from coroutine promise frame (offset 16)
double __seen_promise_load_f64(void *handle) {
    double value;
    memcpy(&value, (char *)handle + 16, 8);
    return value;
}

// ============================================================================
// Stack Region Allocator
// ============================================================================
// LIFO bump allocator: alloc grows a watermark, pop rewinds it.
// No per-object free — free in reverse order only.

typedef struct {
    char  *base;
    size_t capacity;
    size_t offset;   // current watermark
} SeenStackRegion;

int64_t seen_stack_region_new(int64_t capacity) {
    if (capacity <= 0) return 0;
    SeenStackRegion *sr =
        (SeenStackRegion *)seen_try_malloc(sizeof(SeenStackRegion));
    if (!sr) return 0;
    sr->base = (char *)seen_try_malloc(capacity);
    if (!sr->base) {
        free(sr);
        seen_memory_release_reservation(sizeof(SeenStackRegion));
        return 0;
    }
    sr->capacity = (size_t)capacity;
    sr->offset   = 0;
    return (int64_t)(uintptr_t)sr;
}

int64_t seen_stack_region_alloc(int64_t handle, int64_t size) {
    SeenStackRegion *sr = (SeenStackRegion *)(uintptr_t)handle;
    size_t aligned = ((size_t)size + 15) & ~(size_t)15;  // 16-byte align
    if (sr->offset + aligned > sr->capacity) return 0;
    char *ptr = sr->base + sr->offset;
    sr->offset += aligned;
    return (int64_t)(uintptr_t)ptr;
}

void seen_stack_region_pop(int64_t handle, int64_t size) {
    SeenStackRegion *sr = (SeenStackRegion *)(uintptr_t)handle;
    size_t aligned = ((size_t)size + 15) & ~(size_t)15;
    if (sr->offset >= aligned) sr->offset -= aligned;
    else sr->offset = 0;
}

void seen_stack_region_reset(int64_t handle) {
    SeenStackRegion *sr = (SeenStackRegion *)(uintptr_t)handle;
    sr->offset = 0;
}

void seen_stack_region_destroy(int64_t handle) {
    SeenStackRegion *sr = (SeenStackRegion *)(uintptr_t)handle;
    if (sr) {
        seen_memory_release_reservation((int64_t)sr->capacity);
        free(sr->base);
        seen_memory_release_reservation(sizeof(SeenStackRegion));
        free(sr);
    }
}

int64_t seen_stack_region_remaining(int64_t handle) {
    SeenStackRegion *sr = (SeenStackRegion *)(uintptr_t)handle;
    return (int64_t)(sr->capacity - sr->offset);
}

// ============================================================================
// Pool Region Allocator
// ============================================================================
// Fixed-size block pool using a free list. O(1) alloc and free.

typedef struct SeenPoolBlock {
    struct SeenPoolBlock *next;
} SeenPoolBlock;

typedef struct {
    char   *base;
    size_t  block_size;   // user-visible block size (aligned to 16)
    size_t  capacity;     // total number of blocks
    size_t  used;
    SeenPoolBlock *free_list;
} SeenPoolRegion;

int64_t seen_pool_region_new(int64_t block_size, int64_t count) {
    if (block_size <= 0 || count <= 0) return 0;
    size_t bs = ((size_t)block_size + 15) & ~(size_t)15;
    if (bs < sizeof(SeenPoolBlock)) bs = sizeof(SeenPoolBlock);
    if ((uint64_t)count > (uint64_t)INT64_MAX / (uint64_t)bs) return 0;
    SeenPoolRegion *pr =
        (SeenPoolRegion *)seen_try_malloc(sizeof(SeenPoolRegion));
    if (!pr) return 0;
    pr->base = (char *)seen_try_malloc((int64_t)(bs * (size_t)count));
    if (!pr->base) {
        free(pr);
        seen_memory_release_reservation(sizeof(SeenPoolRegion));
        return 0;
    }
    pr->block_size = bs;
    pr->capacity   = (size_t)count;
    pr->used       = 0;
    // Build free list
    pr->free_list = NULL;
    for (size_t i = (size_t)count; i > 0; --i) {
        SeenPoolBlock *blk = (SeenPoolBlock *)(pr->base + (i - 1) * bs);
        blk->next = pr->free_list;
        pr->free_list = blk;
    }
    return (int64_t)(uintptr_t)pr;
}

int64_t seen_pool_region_alloc(int64_t handle) {
    SeenPoolRegion *pr = (SeenPoolRegion *)(uintptr_t)handle;
    if (!pr->free_list) return 0;
    SeenPoolBlock *blk = pr->free_list;
    pr->free_list = blk->next;
    pr->used++;
    return (int64_t)(uintptr_t)blk;
}

void seen_pool_region_free(int64_t handle, int64_t ptr) {
    SeenPoolRegion *pr = (SeenPoolRegion *)(uintptr_t)handle;
    SeenPoolBlock *blk = (SeenPoolBlock *)(uintptr_t)ptr;
    blk->next = pr->free_list;
    pr->free_list = blk;
    if (pr->used > 0) pr->used--;
}

void seen_pool_region_destroy(int64_t handle) {
    SeenPoolRegion *pr = (SeenPoolRegion *)(uintptr_t)handle;
    if (pr) {
        seen_memory_release_reservation(
            (int64_t)(pr->block_size * pr->capacity));
        free(pr->base);
        seen_memory_release_reservation(sizeof(SeenPoolRegion));
        free(pr);
    }
}

void seen_pool_region_reset(int64_t handle) {
    SeenPoolRegion *pr = (SeenPoolRegion *)(uintptr_t)handle;
    pr->used = 0;
    pr->free_list = NULL;
    for (size_t i = pr->capacity; i > 0; --i) {
        SeenPoolBlock *blk = (SeenPoolBlock *)(pr->base + (i - 1) * pr->block_size);
        blk->next = pr->free_list;
        pr->free_list = blk;
    }
}

int64_t seen_pool_region_available(int64_t handle) {
    SeenPoolRegion *pr = (SeenPoolRegion *)(uintptr_t)handle;
    return (int64_t)(pr->capacity - pr->used);
}

// ============================================================================
// Memory-Mapped Region
// ============================================================================

#ifndef _WIN32
#include <sys/mman.h>
#include <fcntl.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <linux/mempolicy.h>
#endif
// MAP_ANONYMOUS may not be defined on macOS with strict C standards
#ifndef MAP_ANONYMOUS
#ifdef MAP_ANON
#define MAP_ANONYMOUS MAP_ANON
#else
#define MAP_ANONYMOUS 0x1000  // macOS value
#endif
#endif
#endif

typedef struct {
    void  *addr;
    size_t length;
    int    fd;       // -1 for anonymous mappings
} SeenMappedRegion;

// flags: 0 = read-only file, 1 = read-write file, 2 = anonymous rw
int64_t seen_mapped_new(int64_t path_len, char *path_data, int64_t size, int64_t flags) {
    if (size <= 0) return 0;
    SeenMappedRegion *mr = (SeenMappedRegion *)seen_try_malloc(
        sizeof(SeenMappedRegion));
    if (!mr) return 0;
    mr->length = (size_t)size;
    mr->fd = -1;

#ifdef _WIN32
    if (flags == 2) {
        // Anonymous mapping: use VirtualAlloc
        mr->addr = VirtualAlloc(NULL, mr->length, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    } else {
        // File-backed mapping
        char pathbuf[4096];
        size_t plen = (size_t)path_len < 4095 ? (size_t)path_len : 4095;
        memcpy(pathbuf, path_data, plen);
        pathbuf[plen] = '\0';

        DWORD access = (flags == 1) ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
        DWORD share = FILE_SHARE_READ;
        HANDLE hFile = CreateFileA(pathbuf, access, share, NULL, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, NULL);
        if (hFile == INVALID_HANDLE_VALUE) {
            seen_runtime_free_budgeted(mr, sizeof(SeenMappedRegion));
            return 0;
        }

        DWORD fProtect = (flags == 1) ? PAGE_READWRITE : PAGE_READONLY;
        HANDLE hMap = CreateFileMappingA(hFile, NULL, fProtect,
                                         (DWORD)(mr->length >> 32),
                                         (DWORD)(mr->length & 0xFFFFFFFF), NULL);
        if (!hMap) {
            CloseHandle(hFile);
            seen_runtime_free_budgeted(mr, sizeof(SeenMappedRegion));
            return 0;
        }

        DWORD mapAccess = (flags == 1) ? FILE_MAP_WRITE : FILE_MAP_READ;
        mr->addr = MapViewOfFile(hMap, mapAccess, 0, 0, mr->length);
        CloseHandle(hMap);
        // Store the file handle as fd (cast for later cleanup)
        mr->fd = (int)(intptr_t)hFile;
    }
    if (!mr->addr) {
        if (mr->fd >= 0) CloseHandle((HANDLE)(intptr_t)mr->fd);
        seen_runtime_free_budgeted(mr, sizeof(SeenMappedRegion));
        return 0;
    }
#else
    if (flags == 2) {
        // Anonymous mapping
        mr->addr = mmap(NULL, mr->length, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    } else {
        // File-backed mapping
        char pathbuf[4096];
        size_t plen = (size_t)path_len < 4095 ? (size_t)path_len : 4095;
        memcpy(pathbuf, path_data, plen);
        pathbuf[plen] = '\0';

        int oflags = (flags == 1) ? O_RDWR : O_RDONLY;
        mr->fd = open(pathbuf, oflags);
        if (mr->fd < 0) {
            seen_runtime_free_budgeted(mr, sizeof(SeenMappedRegion));
            return 0;
        }

        int prot = PROT_READ | ((flags == 1) ? PROT_WRITE : 0);
        int mflags = (flags == 1) ? MAP_SHARED : MAP_PRIVATE;
        mr->addr = mmap(NULL, mr->length, prot, mflags, mr->fd, 0);
    }

    if (mr->addr == MAP_FAILED) {
        if (mr->fd >= 0) close(mr->fd);
        seen_runtime_free_budgeted(mr, sizeof(SeenMappedRegion));
        return 0;
    }
#endif
    return (int64_t)(uintptr_t)mr;
}

int64_t seen_mapped_data(int64_t handle) {
    SeenMappedRegion *mr = (SeenMappedRegion *)(uintptr_t)handle;
    return (int64_t)(uintptr_t)mr->addr;
}

void seen_mapped_sync(int64_t handle) {
    SeenMappedRegion *mr = (SeenMappedRegion *)(uintptr_t)handle;
#ifdef _WIN32
    FlushViewOfFile(mr->addr, mr->length);
#else
    msync(mr->addr, mr->length, MS_SYNC);
#endif
}

void seen_mapped_free(int64_t handle) {
    SeenMappedRegion *mr = (SeenMappedRegion *)(uintptr_t)handle;
    if (mr) {
#ifdef _WIN32
        if (mr->addr) UnmapViewOfFile(mr->addr);
        if (mr->fd >= 0) CloseHandle((HANDLE)(intptr_t)mr->fd);
#else
        munmap(mr->addr, mr->length);
        if (mr->fd >= 0) close(mr->fd);
#endif
        seen_runtime_free_budgeted(mr, sizeof(SeenMappedRegion));
    }
}

int64_t seen_mapped_length(int64_t handle) {
    SeenMappedRegion *mr = (SeenMappedRegion *)(uintptr_t)handle;
    return (int64_t)mr->length;
}

// ============================================================================
// Filesystem and direct-I/O adapter
// ============================================================================

typedef struct SeenFsFile {
#ifdef _WIN32
    intptr_t fd;
#else
    int fd;
#endif
    uint64_t alignment;
    bool direct_active;
} SeenFsFile;

// Duplicate one explicitly direct-I/O file descriptor for an independent
// completion owner. Seen retains all queue, buffer and cancellation policy.
int64_t seen_uring_duplicate_file(uint64_t source) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
    if (!source) return -EBADF;
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)source;
    if (file->fd < 0) return -EBADF;
    int result = fcntl(file->fd, F_DUPFD_CLOEXEC, 3);
    return result < 0 ? -(int64_t)errno : (int64_t)result;
#else
    (void)source; return -38;
#endif
}

int32_t seen_async_completion_duplicate_file(uint64_t source, int64_t *descriptor) {
#if defined(__linux__) && defined(__x86_64__)
    if (!source || !descriptor || *descriptor != -1) return 1;
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)source;
    if (!file->direct_active || file->fd < 0) return 4;
    int flags = fcntl(file->fd, F_GETFL);
    if (flags < 0) return seen_async_completion_errno(errno);
    if (!(flags & O_DIRECT)) return 4;
    int duplicate = fcntl(file->fd, F_DUPFD_CLOEXEC, 3);
    if (duplicate < 0) return seen_async_completion_errno(errno);
    *descriptor = duplicate; return 0;
#else
    (void)source; (void)descriptor; return 4;
#endif
}

typedef struct SeenFsDirectory {
#ifdef _WIN32
    int unsupported;
#else
    DIR *directory;
    struct dirent *current;
#endif
} SeenFsDirectory;

static int seen_fs_copy_path(int64_t path_len, const char *path_data,
                             char path[4096]) {
    if (!path_data || path_len <= 0 || path_len >= 4096) return 0;
    if (memchr(path_data, '\0', (size_t)path_len) != NULL) return 0;
    memcpy(path, path_data, (size_t)path_len);
    path[path_len] = '\0';
    return 1;
}

static int32_t seen_fs_status_from_errno(int error, int32_t fallback) {
    switch (error) {
        case 0: return SEEN_FS_OK;
        case EINVAL: return SEEN_FS_INVALID;
#ifdef ENOTSUP
        case ENOTSUP: return SEEN_FS_UNSUPPORTED;
#endif
#if defined(EOPNOTSUPP) && (!defined(ENOTSUP) || EOPNOTSUPP != ENOTSUP)
        case EOPNOTSUPP: return SEEN_FS_UNSUPPORTED;
#endif
        case ENOENT: return SEEN_FS_NOT_FOUND;
        case EEXIST: return SEEN_FS_EXISTS;
        case ERANGE:
        case EOVERFLOW: return SEEN_FS_RANGE;
        case EBUSY:
        case EAGAIN: return SEEN_FS_BUSY;
        case EXDEV: return SEEN_FS_CROSS_DEVICE;
        case ENOTDIR: return SEEN_FS_NOT_DIRECTORY;
        case ELOOP: return SEEN_FS_SYMLINK;
        case ENOSPC:
#ifdef EDQUOT
        case EDQUOT:
#endif
            return SEEN_FS_NO_SPACE;
        default: return fallback;
    }
}

static int seen_fs_u64_fits_offset(uint64_t value) {
    return value <= (uint64_t)INT64_MAX;
}

int32_t seen_fs_open(int64_t path_len, const char *path_data, int32_t flags,
                     int32_t direct_mode, uint64_t *out_handle,
                     uint64_t *out_alignment, int32_t *out_direct_active,
                     uint64_t *out_fallback_count) {
    char path[4096];
    if (!out_handle || !out_alignment || !out_direct_active ||
        !out_fallback_count || direct_mode < 0 || direct_mode > 2 ||
        !seen_fs_copy_path(path_len, path_data, path)) return SEEN_FS_INVALID;
    *out_handle = 0;
    *out_alignment = 0;
    *out_direct_active = 0;
    *out_fallback_count = 0;
#ifdef _WIN32
    (void)flags;
    return direct_mode == 2 ? SEEN_FS_UNSUPPORTED : SEEN_FS_UNSUPPORTED;
#else
    bool read = (flags & 1) != 0;
    bool write = (flags & 2) != 0;
    if (!read && !write) return SEEN_FS_INVALID;
    int native_flags = read && write ? O_RDWR : write ? O_WRONLY : O_RDONLY;
    if ((flags & 4) != 0) native_flags |= O_CREAT;
    if ((flags & 8) != 0) native_flags |= O_TRUNC;
    if ((flags & 16) != 0) native_flags |= O_APPEND;
    if ((flags & 32) != 0) native_flags |= O_EXCL;
#ifdef O_DIRECTORY
    if ((flags & 64) != 0) native_flags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
    if ((flags & 128) != 0) native_flags |= O_NOFOLLOW;
#endif
#ifdef O_NONBLOCK
    if ((flags & 256) != 0) native_flags |= O_NONBLOCK;
#else
    if ((flags & 256) != 0) return SEEN_FS_UNSUPPORTED;
#endif
#ifdef O_CLOEXEC
    native_flags |= O_CLOEXEC;
#endif
    int base_flags = native_flags;
    bool direct_requested_active = false;
#if defined(__linux__) && defined(O_DIRECT)
    if (direct_mode != 0) {
        native_flags |= O_DIRECT;
        direct_requested_active = true;
    }
#else
    if (direct_mode == 2) return SEEN_FS_UNSUPPORTED;
    if (direct_mode == 1) *out_fallback_count = 1;
#endif
    int fd;
    do { fd = open(path, native_flags, 0666); } while (fd < 0 && errno == EINTR);
#if defined(__linux__) && defined(O_DIRECT)
    if (fd < 0 && direct_mode == 1 &&
        (errno == EINVAL || errno == ENOTSUP || errno == EOPNOTSUPP)) {
        do { fd = open(path, base_flags, 0666); }
        while (fd < 0 && errno == EINTR);
        if (fd >= 0) {
            *out_fallback_count = 1;
            direct_requested_active = false;
        }
    }
#endif
    if (fd < 0) return seen_fs_status_from_errno(errno, SEEN_FS_OPEN_FAILED);
    /* Only a successful O_CREAT|O_EXCL open owns a newly created path.
       Ordinary opens and failed exclusive opens never authorize unlink. */
    bool created_exclusively = (flags & (4 | 32)) == (4 | 32);
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int error = errno;
        if (created_exclusively) (void)unlink(path);
        close(fd);
        return seen_fs_status_from_errno(error, SEEN_FS_IO_FAILED);
    }
    SeenFsFile *file = (SeenFsFile *)seen_try_malloc(sizeof(*file));
    if (!file) {
        if (created_exclusively) (void)unlink(path);
        close(fd);
        return SEEN_FS_OPEN_FAILED;
    }
    file->fd = fd;
    file->alignment = st.st_blksize > 0 ? (uint64_t)st.st_blksize : 4096U;
    if (file->alignment < 512U) file->alignment = 512U;
    file->direct_active = direct_requested_active;
    *out_handle = (uint64_t)(uintptr_t)file;
    *out_alignment = file->alignment;
    *out_direct_active = file->direct_active ? 1 : 0;
    return SEEN_FS_OK;
#endif
}

int32_t seen_fs_close(uint64_t *handle) {
    if (!handle) return SEEN_FS_INVALID;
    if (*handle == 0) return SEEN_FS_OK;
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)*handle;
#ifdef _WIN32
    (void)file;
    return SEEN_FS_UNSUPPORTED;
#else
    /* Consume the opaque owner after one attempt, including close errors.
       Retrying an interrupted close can destroy a newly reused descriptor. */
    int result = close(file->fd);
    int32_t status = result == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    seen_runtime_free_budgeted(file, sizeof(*file));
    *handle = 0;
    return status;
#endif
}

int32_t seen_fs_close_value(uint64_t handle) {
    return seen_fs_close(&handle);
}

int32_t seen_fs_metadata(uint64_t handle, uint64_t *out_size,
                         int32_t *out_kind, uint64_t *out_mode,
                         int64_t *out_mtime_ns, uint64_t *out_device,
                         uint64_t *out_inode, uint64_t *out_links) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file || !out_size || !out_kind || !out_mode || !out_mtime_ns ||
        !out_device || !out_inode || !out_links) return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    struct stat st;
    if (fstat(file->fd, &st) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    if (st.st_size < 0) return SEEN_FS_RANGE;
    *out_size = (uint64_t)st.st_size;
    *out_kind = S_ISREG(st.st_mode) ? 1 : S_ISDIR(st.st_mode) ? 2 :
        S_ISLNK(st.st_mode) ? 3 : 4;
    *out_mode = (uint64_t)st.st_mode;
#if defined(__APPLE__)
    *out_mtime_ns = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL +
        (int64_t)st.st_mtimespec.tv_nsec;
#else
    *out_mtime_ns = (int64_t)st.st_mtim.tv_sec * 1000000000LL +
        (int64_t)st.st_mtim.tv_nsec;
#endif
    *out_device = (uint64_t)st.st_dev;
    *out_inode = (uint64_t)st.st_ino;
    *out_links = (uint64_t)st.st_nlink;
    return SEEN_FS_OK;
#endif
}

static int32_t seen_fs_check_io(SeenFsFile *file, uint64_t file_offset,
                                uint64_t buffer_length,
                                uint64_t buffer_offset, uint64_t count) {
    if (!file || !seen_fs_u64_fits_offset(file_offset) ||
        buffer_offset > buffer_length || count > buffer_length - buffer_offset ||
        count > (uint64_t)SSIZE_MAX ||
        count > (uint64_t)INT64_MAX - file_offset) return SEEN_FS_RANGE;
    if (file->direct_active && ((file_offset % file->alignment) != 0 ||
        (count % file->alignment) != 0)) return SEEN_FS_ALIGNMENT;
    return SEEN_FS_OK;
}

int32_t seen_fs_read_at(uint64_t handle, uint64_t file_offset, void *buffer,
                        uint64_t buffer_length, uint64_t buffer_offset,
                        uint64_t count, uint64_t *out_read) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!buffer || !out_read) return SEEN_FS_INVALID;
    *out_read = 0;
    int32_t check = seen_fs_check_io(file, file_offset, buffer_length,
                                     buffer_offset, count);
    if (check != SEEN_FS_OK) return check;
    if (file->direct_active &&
        ((uintptr_t)((uint8_t *)buffer + buffer_offset) % file->alignment) != 0)
        return SEEN_FS_ALIGNMENT;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    ssize_t result;
    do { result = pread(file->fd, (uint8_t *)buffer + buffer_offset,
                        (size_t)count, (off_t)file_offset); }
    while (result < 0 && errno == EINTR);
    if (result < 0) return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    *out_read = (uint64_t)result;
    return SEEN_FS_OK;
#endif
}

int32_t seen_fs_write_at(uint64_t handle, uint64_t file_offset,
                         const void *buffer, uint64_t buffer_length,
                         uint64_t buffer_offset, uint64_t count,
                         uint64_t *out_written) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!buffer || !out_written) return SEEN_FS_INVALID;
    *out_written = 0;
    int32_t check = seen_fs_check_io(file, file_offset, buffer_length,
                                     buffer_offset, count);
    if (check != SEEN_FS_OK) return check;
    if (file->direct_active &&
        ((uintptr_t)((const uint8_t *)buffer + buffer_offset) % file->alignment) != 0)
        return SEEN_FS_ALIGNMENT;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    ssize_t result;
    do { result = pwrite(file->fd, (const uint8_t *)buffer + buffer_offset,
                         (size_t)count, (off_t)file_offset); }
    while (result < 0 && errno == EINTR);
    if (result < 0) return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    *out_written = (uint64_t)result;
    return SEEN_FS_OK;
#endif
}

int32_t seen_fs_pread_array(uint64_t handle, uint64_t file_offset,
                            SeenArray *bytes, int64_t array_offset,
                            int64_t count, uint64_t *out_read) {
    if (!bytes || !out_read || array_offset < 0 || count < 0 ||
        bytes->element_size != (int64_t)sizeof(int64_t) ||
        array_offset > bytes->len || count > bytes->len - array_offset)
        return SEEN_FS_INVALID;
    *out_read = 0;
    if (count == 0) return SEEN_FS_OK;
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    int64_t alignment = file && file->direct_active ?
        (int64_t)file->alignment : (int64_t)sizeof(void *);
    uint8_t *buffer = file && file->direct_active ?
        (uint8_t *)seen_try_aligned_realloc(NULL, 0, count, alignment) :
        (uint8_t *)seen_try_malloc(count);
    if (!buffer) return SEEN_FS_IO_FAILED;
    uint64_t got = 0;
    int32_t status = seen_fs_read_at(handle, file_offset, buffer,
        (uint64_t)count, 0, (uint64_t)count, &got);
    if (status == SEEN_FS_OK) {
        int64_t *values = (int64_t *)bytes->data;
        for (uint64_t i = 0; i < got; ++i) values[array_offset + (int64_t)i] = buffer[i];
        *out_read = got;
    }
    if (file && file->direct_active)
        seen_aligned_buffer_free(buffer, count, alignment);
    else
        seen_runtime_free_budgeted(buffer, count);
    return status;
}

int32_t seen_fs_pwrite_array(uint64_t handle, uint64_t file_offset,
                             SeenArray *bytes, int64_t array_offset,
                             int64_t count, uint64_t *out_written) {
    if (!bytes || !out_written || array_offset < 0 || count < 0 ||
        bytes->element_size != (int64_t)sizeof(int64_t) ||
        array_offset > bytes->len || count > bytes->len - array_offset)
        return SEEN_FS_INVALID;
    *out_written = 0;
    if (count == 0) return SEEN_FS_OK;
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    int64_t alignment = file && file->direct_active ?
        (int64_t)file->alignment : (int64_t)sizeof(void *);
    uint8_t *buffer = file && file->direct_active ?
        (uint8_t *)seen_try_aligned_realloc(NULL, 0, count, alignment) :
        (uint8_t *)seen_try_malloc(count);
    if (!buffer) return SEEN_FS_IO_FAILED;
    int64_t *values = (int64_t *)bytes->data;
    for (int64_t i = 0; i < count; ++i) {
        if (values[array_offset + i] < 0 || values[array_offset + i] > 255) {
            if (file && file->direct_active)
                seen_aligned_buffer_free(buffer, count, alignment);
            else
                seen_runtime_free_budgeted(buffer, count);
            return SEEN_FS_RANGE;
        }
        buffer[i] = (uint8_t)values[array_offset + i];
    }
    int32_t status = seen_fs_write_at(handle, file_offset, buffer,
        (uint64_t)count, 0, (uint64_t)count, out_written);
    if (file && file->direct_active)
        seen_aligned_buffer_free(buffer, count, alignment);
    else
        seen_runtime_free_budgeted(buffer, count);
    return status;
}

int64_t seen_fs_pread_array_result(uint64_t handle, uint64_t file_offset,
                                  SeenArray *bytes, int64_t array_offset,
                                  int64_t count) {
    uint64_t transferred = 0;
    int32_t status = seen_fs_pread_array(handle, file_offset, bytes,
        array_offset, count, &transferred);
    if (status != SEEN_FS_OK) return -(int64_t)status;
    if (transferred > (uint64_t)INT64_MAX) return -(int64_t)SEEN_FS_RANGE;
    return (int64_t)transferred;
}

int64_t seen_fs_pwrite_array_result(uint64_t handle, uint64_t file_offset,
                                   SeenArray *bytes, int64_t array_offset,
                                   int64_t count) {
    uint64_t transferred = 0;
    int32_t status = seen_fs_pwrite_array(handle, file_offset, bytes,
        array_offset, count, &transferred);
    if (status != SEEN_FS_OK) return -(int64_t)status;
    if (transferred > (uint64_t)INT64_MAX) return -(int64_t)SEEN_FS_RANGE;
    return (int64_t)transferred;
}

int32_t seen_fs_sync(uint64_t handle, int32_t data_only) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file) return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    int result;
#if defined(__APPLE__)
    (void)data_only;
    result = fsync(file->fd);
#else
    result = data_only ? fdatasync(file->fd) : fsync(file->fd);
#endif
    return result == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

int32_t seen_fs_preallocate(uint64_t handle, uint64_t offset, uint64_t length) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file || !seen_fs_u64_fits_offset(offset) ||
        !seen_fs_u64_fits_offset(length) ||
        length > (uint64_t)INT64_MAX - offset)
        return SEEN_FS_RANGE;
#if defined(__linux__)
    int result = fallocate(file->fd, 0, (off_t)offset, (off_t)length);
    return result == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#elif defined(__APPLE__)
    /* F_PREALLOCATE reserves storage without changing the logical file size.
       Match POSIX fallocate by extending the file after a successful reserve. */
    off_t end = (off_t)(offset + length);
    struct stat current;
    if (fstat(file->fd, &current) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    if (current.st_size >= end) return SEEN_FS_OK;
    fstore_t store = {0};
    store.fst_flags = F_ALLOCATEALL;
    store.fst_posmode = F_PEOFPOSMODE;
    store.fst_offset = 0;
    store.fst_length = end - current.st_size;
    if (fcntl(file->fd, F_PREALLOCATE, &store) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    if (ftruncate(file->fd, end) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    return SEEN_FS_OK;
#elif !defined(_WIN32)
    int result = posix_fallocate(file->fd, (off_t)offset, (off_t)length);
    return result == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(result, SEEN_FS_IO_FAILED);
#else
    return SEEN_FS_UNSUPPORTED;
#endif
}

int32_t seen_fs_truncate(uint64_t handle, uint64_t length) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file || !seen_fs_u64_fits_offset(length)) return SEEN_FS_RANGE;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    return ftruncate(file->fd, (off_t)length) == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

int32_t seen_fs_punch_hole(uint64_t handle, uint64_t offset, uint64_t length) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file || !seen_fs_u64_fits_offset(offset) ||
        !seen_fs_u64_fits_offset(length) ||
        length > (uint64_t)INT64_MAX - offset)
        return SEEN_FS_RANGE;
#if defined(__linux__) && defined(FALLOC_FL_PUNCH_HOLE)
    return fallocate(file->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                     (off_t)offset, (off_t)length) == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#else
    return SEEN_FS_UNSUPPORTED;
#endif
}

int32_t seen_fs_space(uint64_t handle, uint64_t *out_available,
                      uint64_t *out_total, uint64_t *out_block_size) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file || !out_available || !out_total || !out_block_size)
        return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    struct statvfs info;
    if (fstatvfs(file->fd, &info) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    if (info.f_frsize != 0 &&
        ((uint64_t)info.f_bavail > UINT64_MAX / (uint64_t)info.f_frsize ||
         (uint64_t)info.f_blocks > UINT64_MAX / (uint64_t)info.f_frsize))
        return SEEN_FS_RANGE;
    *out_available = (uint64_t)info.f_bavail * (uint64_t)info.f_frsize;
    *out_total = (uint64_t)info.f_blocks * (uint64_t)info.f_frsize;
    *out_block_size = (uint64_t)(info.f_frsize ? info.f_frsize : info.f_bsize);
    return SEEN_FS_OK;
#endif
}

int32_t seen_fs_lock(uint64_t handle, int32_t exclusive, int32_t wait) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file) return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    int operation = exclusive ? LOCK_EX : LOCK_SH;
    if (!wait) operation |= LOCK_NB;
    return flock(file->fd, operation) == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

int32_t seen_fs_unlock(uint64_t handle) {
    SeenFsFile *file = (SeenFsFile *)(uintptr_t)handle;
    if (!file) return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    return flock(file->fd, LOCK_UN) == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

int32_t seen_fs_random_u64(uint64_t *out_value) {
    if (!out_value) return SEEN_FS_INVALID;
    // Deterministic code must use deterministicRandomAt(context, counter).
    // Ambient entropy has no stable scheduling/order contract and therefore
    // fails closed instead of silently deriving a mutable global stream.
    if (g_seen_deterministic_inputs.enabled) return SEEN_FS_UNSUPPORTED;
#if defined(__linux__)
    ssize_t result;
    do { result = getrandom(out_value, sizeof(*out_value), 0); }
    while (result < 0 && errno == EINTR);
    return result == (ssize_t)sizeof(*out_value) ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#elif !defined(_WIN32)
    arc4random_buf(out_value, sizeof(*out_value));
    return SEEN_FS_OK;
#else
    return SEEN_FS_UNSUPPORTED;
#endif
}

int32_t seen_fs_create_directory(int64_t path_len, const char *path_data,
                                 uint64_t mode) {
    char path[4096];
    if (!seen_fs_copy_path(path_len, path_data, path) || mode > 07777U)
        return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    return mkdir(path, (mode_t)mode) == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

int32_t seen_fs_path_kind(int64_t path_len, const char *path_data,
                          int32_t *out_kind) {
    char path[4096];
    if (!out_kind || !seen_fs_copy_path(path_len, path_data, path))
        return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    struct stat st;
    if (lstat(path, &st) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    *out_kind = S_ISREG(st.st_mode) ? 1 : S_ISDIR(st.st_mode) ? 2 :
        S_ISLNK(st.st_mode) ? 3 : 4;
    return SEEN_FS_OK;
#endif
}

int64_t seen_fs_path_kind_result(int64_t path_len, const char *path_data) {
    int32_t kind = 0;
    int32_t status = seen_fs_path_kind(path_len, path_data, &kind);
    return status == SEEN_FS_OK ? (int64_t)kind : -(int64_t)status;
}

int32_t seen_fs_remove_path(int64_t path_len, const char *path_data,
                            int32_t directory) {
    char path[4096];
    if (!seen_fs_copy_path(path_len, path_data, path)) return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    int result = directory ? rmdir(path) : unlink(path);
    return result == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

int32_t seen_fs_rename(int64_t source_len, const char *source_data,
                       int64_t destination_len, const char *destination_data,
                       int32_t no_replace) {
    char source[4096], destination[4096];
    if (!seen_fs_copy_path(source_len, source_data, source) ||
        !seen_fs_copy_path(destination_len, destination_data, destination))
        return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    if (no_replace) {
#if defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
        if (syscall(SYS_renameat2, AT_FDCWD, source, AT_FDCWD, destination,
                    RENAME_NOREPLACE) == 0) return SEEN_FS_OK;
        if (errno != ENOSYS && errno != EINVAL)
            return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
        /* A check-then-rename fallback would violate no-replace atomics. */
        return SEEN_FS_UNSUPPORTED;
    }
    return rename(source, destination) == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

int32_t seen_fs_symlink(int64_t target_len, const char *target_data,
                        int64_t link_len, const char *link_data) {
    char target[4096], link_path[4096];
    if (!seen_fs_copy_path(target_len, target_data, target) ||
        !seen_fs_copy_path(link_len, link_data, link_path)) return SEEN_FS_INVALID;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    return symlink(target, link_path) == 0 ? SEEN_FS_OK :
        seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
#endif
}

SeenString seen_fs_readlink(int64_t path_len, const char *path_data,
                            int32_t *out_status) {
    SeenString empty = {0, ""};
    char path[4096], target[4096];
    if (!out_status || !seen_fs_copy_path(path_len, path_data, path)) {
        if (out_status) *out_status = SEEN_FS_INVALID;
        return empty;
    }
#ifdef _WIN32
    *out_status = SEEN_FS_UNSUPPORTED;
    return empty;
#else
    ssize_t length = readlink(path, target, sizeof(target) - 1U);
    if (length < 0) {
        *out_status = seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
        return empty;
    }
    if ((size_t)length == sizeof(target) - 1U) {
        *out_status = SEEN_FS_RANGE;
        return empty;
    }
    target[length] = '\0';
    *out_status = SEEN_FS_OK;
    return seen_str_owned_cstr(target, "link target");
#endif
}

int32_t seen_fs_directory_open(int64_t path_len, const char *path_data,
                               uint64_t *out_handle) {
    char path[4096];
    if (!out_handle || !seen_fs_copy_path(path_len, path_data, path))
        return SEEN_FS_INVALID;
    *out_handle = 0;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    DIR *directory = opendir(path);
    if (!directory) return seen_fs_status_from_errno(errno, SEEN_FS_OPEN_FAILED);
    SeenFsDirectory *iterator =
        (SeenFsDirectory *)seen_try_malloc(sizeof(*iterator));
    if (!iterator) {
        closedir(directory);
        return SEEN_FS_OPEN_FAILED;
    }
    iterator->directory = directory;
    iterator->current = NULL;
    *out_handle = (uint64_t)(uintptr_t)iterator;
    return SEEN_FS_OK;
#endif
}

SeenString seen_fs_directory_next(uint64_t handle, int32_t *out_kind,
                                  int32_t *out_status) {
    SeenString empty = {0, ""};
    SeenFsDirectory *iterator = (SeenFsDirectory *)(uintptr_t)handle;
    if (!iterator || !out_kind || !out_status) {
        if (out_status) *out_status = SEEN_FS_INVALID;
        return empty;
    }
#ifdef _WIN32
    *out_status = SEEN_FS_UNSUPPORTED;
    return empty;
#else
    errno = 0;
    struct dirent *entry;
    do { entry = readdir(iterator->directory); }
    while (entry && (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")));
    if (!entry) {
        *out_status = errno == 0 ? SEEN_FS_END :
            seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
        return empty;
    }
    *out_kind = entry->d_type == DT_REG ? 1 : entry->d_type == DT_DIR ? 2 :
        entry->d_type == DT_LNK ? 3 : 4;
    *out_status = SEEN_FS_OK;
    return seen_str_owned_cstr(entry->d_name, "directory entry");
#endif
}

int64_t seen_fs_directory_advance(uint64_t handle) {
    SeenFsDirectory *iterator = (SeenFsDirectory *)(uintptr_t)handle;
    if (!iterator) return -(int64_t)SEEN_FS_INVALID;
#ifdef _WIN32
    return -(int64_t)SEEN_FS_UNSUPPORTED;
#else
    errno = 0;
    struct dirent *entry;
    do { entry = readdir(iterator->directory); }
    while (entry && (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")));
    iterator->current = entry;
    if (!entry) {
        return errno == 0 ? 0 :
            -(int64_t)seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    }
    return entry->d_type == DT_REG ? 1 : entry->d_type == DT_DIR ? 2 :
        entry->d_type == DT_LNK ? 3 : 4;
#endif
}

SeenString seen_fs_directory_current_name(uint64_t handle) {
    SeenFsDirectory *iterator = (SeenFsDirectory *)(uintptr_t)handle;
    SeenString empty = {0, ""};
#ifdef _WIN32
    (void)iterator;
    return empty;
#else
    if (!iterator || !iterator->current) return empty;
    return seen_str_owned_cstr(iterator->current->d_name, "directory entry");
#endif
}

int32_t seen_fs_directory_close(uint64_t *handle) {
    if (!handle) return SEEN_FS_INVALID;
    if (*handle == 0) return SEEN_FS_OK;
    SeenFsDirectory *iterator = (SeenFsDirectory *)(uintptr_t)*handle;
#ifdef _WIN32
    return SEEN_FS_UNSUPPORTED;
#else
    if (closedir(iterator->directory) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    seen_runtime_free_budgeted(iterator, sizeof(*iterator));
    *handle = 0;
    return SEEN_FS_OK;
#endif
}

int32_t seen_fs_directory_close_value(uint64_t handle) {
    return seen_fs_directory_close(&handle);
}

int32_t seen_fs_filesystem_kind(int64_t path_len, const char *path_data,
                                int32_t *out_kind) {
    char path[4096];
    if (!out_kind || !seen_fs_copy_path(path_len, path_data, path))
        return SEEN_FS_INVALID;
#if defined(__linux__)
    struct statfs info;
    if (statfs(path, &info) != 0)
        return seen_fs_status_from_errno(errno, SEEN_FS_IO_FAILED);
    *out_kind = info.f_type == EXT4_SUPER_MAGIC ? 1 :
        info.f_type == XFS_SUPER_MAGIC ? 2 : 0;
    return SEEN_FS_OK;
#else
    return SEEN_FS_UNSUPPORTED;
#endif
}

int64_t seen_fs_filesystem_kind_result(int64_t path_len,
                                       const char *path_data) {
    int32_t kind = 0;
    int32_t status = seen_fs_filesystem_kind(path_len, path_data, &kind);
    return status == SEEN_FS_OK ? (int64_t)kind : -(int64_t)status;
}

typedef struct SeenMappedFileV2 {
#ifdef _WIN32
    HANDLE file;
#else
    int fd;
#endif
    uint64_t length;
    uint64_t active_windows;
} SeenMappedFileV2;

typedef struct SeenMappedWindowV2 {
    SeenMappedFileV2 *owner;
    void *mapping;
    size_t mapping_length;
    const uint8_t *data;
    uint64_t offset;
    uint64_t length;
    bool locked;
} SeenMappedWindowV2;

#ifdef SEEN_RUNTIME_TESTING
static int32_t seen_mapped_test_unlock_failures = 0;
static int32_t seen_mapped_test_unmap_failures = 0;
static int32_t seen_mapped_test_file_close_failures = 0;

void seen_mapped_test_set_close_failures(int32_t unlock_failures,
                                         int32_t unmap_failures,
                                         int32_t file_close_failures) {
    seen_mapped_test_unlock_failures = unlock_failures > 0
        ? unlock_failures : 0;
    seen_mapped_test_unmap_failures = unmap_failures > 0
        ? unmap_failures : 0;
    seen_mapped_test_file_close_failures = file_close_failures > 0
        ? file_close_failures : 0;
}
#endif

static int seen_mapped_copy_path(int64_t path_len, const char *path_data,
                                 char path[4096]) {
    if (!path_data || path_len <= 0 || path_len >= 4096) return 0;
    if (memchr(path_data, '\0', (size_t)path_len) != NULL) return 0;
    memcpy(path, path_data, (size_t)path_len);
    path[path_len] = '\0';
    return 1;
}

int32_t seen_mapped_file_open_readonly(int64_t path_len, const char *path_data,
                                       uint64_t *out_handle,
                                       uint64_t *out_length) {
    char path[4096];
    if (!out_handle || !out_length ||
        !seen_mapped_copy_path(path_len, path_data, path)) {
        return SEEN_MMAP_INVALID;
    }
    *out_handle = 0;
    *out_length = 0;
    SeenMappedFileV2 *file = (SeenMappedFileV2 *)seen_try_malloc(sizeof(*file));
    if (!file) return SEEN_MMAP_OPEN_FAILED;
    memset(file, 0, sizeof(*file));
#ifdef _WIN32
    file->file = CreateFileA(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file->file == INVALID_HANDLE_VALUE) {
        seen_runtime_free_budgeted(file, sizeof(*file));
        return SEEN_MMAP_OPEN_FAILED;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file->file, &size) || size.QuadPart < 0) {
        CloseHandle(file->file);
        seen_runtime_free_budgeted(file, sizeof(*file));
        return SEEN_MMAP_STAT_FAILED;
    }
    file->length = (uint64_t)size.QuadPart;
#else
    file->fd = open(path, O_RDONLY
#ifdef O_CLOEXEC
        | O_CLOEXEC
#endif
    );
    if (file->fd < 0) {
        seen_runtime_free_budgeted(file, sizeof(*file));
        return SEEN_MMAP_OPEN_FAILED;
    }
    struct stat st;
    if (fstat(file->fd, &st) != 0 || st.st_size < 0) {
        close(file->fd);
        seen_runtime_free_budgeted(file, sizeof(*file));
        return SEEN_MMAP_STAT_FAILED;
    }
    file->length = (uint64_t)st.st_size;
#endif
    *out_length = file->length;
    *out_handle = (uint64_t)(uintptr_t)file;
    return SEEN_MMAP_OK;
}

int32_t seen_mapped_file_open_readonly_string(SeenString path,
                                              uint64_t *out_handle,
                                              uint64_t *out_length) {
    return seen_mapped_file_open_readonly(seen_str_len(path), seen_str_ptr(&path), out_handle,
                                          out_length);
}

int32_t seen_mapped_file_length(uint64_t handle, uint64_t *out_length) {
    SeenMappedFileV2 *file = (SeenMappedFileV2 *)(uintptr_t)handle;
    if (!file || !out_length) return SEEN_MMAP_INVALID;
#ifdef _WIN32
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file->file, &size) || size.QuadPart < 0)
        return SEEN_MMAP_STAT_FAILED;
    *out_length = (uint64_t)size.QuadPart;
#else
    struct stat st;
    if (fstat(file->fd, &st) != 0 || st.st_size < 0)
        return SEEN_MMAP_STAT_FAILED;
    *out_length = (uint64_t)st.st_size;
#endif
    return *out_length < file->length ? SEEN_MMAP_TRUNCATED : SEEN_MMAP_OK;
}

int32_t seen_mapped_file_window(uint64_t file_handle, uint64_t offset,
                                uint64_t length, uint64_t *out_window,
                                const uint8_t **out_data) {
    SeenMappedFileV2 *file = (SeenMappedFileV2 *)(uintptr_t)file_handle;
    if (!file || !out_window || !out_data) return SEEN_MMAP_INVALID;
    *out_window = 0;
    *out_data = NULL;
    if (length == 0 || offset > UINT64_MAX - length ||
        offset + length > file->length || length > (uint64_t)SIZE_MAX)
        return SEEN_MMAP_RANGE;
    uint64_t current = 0;
    int32_t status = seen_mapped_file_length(file_handle, &current);
    if (status != SEEN_MMAP_OK || offset + length > current)
        return status == SEEN_MMAP_OK ? SEEN_MMAP_TRUNCATED : status;
    SeenMappedWindowV2 *window =
        (SeenMappedWindowV2 *)seen_try_malloc(sizeof(*window));
    if (!window) return SEEN_MMAP_MAP_FAILED;
    memset(window, 0, sizeof(*window));
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    uint64_t granularity = (uint64_t)info.dwAllocationGranularity;
#else
    long page_size_long = sysconf(_SC_PAGE_SIZE);
    if (page_size_long <= 0) {
        seen_runtime_free_budgeted(window, sizeof(*window));
        return SEEN_MMAP_MAP_FAILED;
    }
    uint64_t granularity = (uint64_t)page_size_long;
#endif
    uint64_t aligned_offset = offset - (offset % granularity);
    uint64_t delta = offset - aligned_offset;
    if (delta > SIZE_MAX || length > SIZE_MAX - delta) {
        seen_runtime_free_budgeted(window, sizeof(*window));
        return SEEN_MMAP_RANGE;
    }
    size_t map_length = (size_t)(delta + length);
#ifdef _WIN32
    HANDLE mapping = CreateFileMappingA(file->file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!mapping) {
        seen_runtime_free_budgeted(window, sizeof(*window));
        return SEEN_MMAP_MAP_FAILED;
    }
    void *base = MapViewOfFile(mapping, FILE_MAP_READ,
        (DWORD)(aligned_offset >> 32), (DWORD)aligned_offset, map_length);
    CloseHandle(mapping);
    if (!base) {
        seen_runtime_free_budgeted(window, sizeof(*window));
        return SEEN_MMAP_MAP_FAILED;
    }
#else
    void *base = mmap(NULL, map_length, PROT_READ, MAP_PRIVATE, file->fd,
                      (off_t)aligned_offset);
    if (base == MAP_FAILED) {
        seen_runtime_free_budgeted(window, sizeof(*window));
        return SEEN_MMAP_MAP_FAILED;
    }
#endif
    window->owner = file;
    window->mapping = base;
    window->mapping_length = map_length;
    window->data = (const uint8_t *)base + delta;
    window->offset = offset;
    window->length = length;
    file->active_windows++;
    *out_window = (uint64_t)(uintptr_t)window;
    *out_data = window->data;
    return SEEN_MMAP_OK;
}

int32_t seen_mapped_window_validate(uint64_t window_handle) {
    SeenMappedWindowV2 *window = (SeenMappedWindowV2 *)(uintptr_t)window_handle;
    if (!window || !window->owner) return SEEN_MMAP_INVALID;
    uint64_t current = 0;
    int32_t status = seen_mapped_file_length(
        (uint64_t)(uintptr_t)window->owner, &current);
    if (status != SEEN_MMAP_OK) return status;
    if (window->offset > UINT64_MAX - window->length ||
        window->offset + window->length > current) return SEEN_MMAP_TRUNCATED;
    return SEEN_MMAP_OK;
}

int32_t seen_mapped_window_advise(uint64_t window_handle, int32_t advice) {
    SeenMappedWindowV2 *window = (SeenMappedWindowV2 *)(uintptr_t)window_handle;
    if (!window || advice < 0 || advice > 5) return SEEN_MMAP_INVALID;
#ifdef _WIN32
    (void)advice;
    return SEEN_MMAP_UNSUPPORTED;
#else
    int native_advice = advice == 0 ? MADV_NORMAL :
        advice == 1 ? MADV_SEQUENTIAL :
        advice == 2 ? MADV_RANDOM :
        advice == 3 ? MADV_WILLNEED :
#ifdef MADV_HUGEPAGE
        advice == 4 ? MADV_HUGEPAGE :
#else
        advice == 4 ? -1 :
#endif
        MADV_DONTNEED;
    if (native_advice < 0) return SEEN_MMAP_UNSUPPORTED;
    return madvise(window->mapping, window->mapping_length, native_advice) == 0
        ? SEEN_MMAP_OK : SEEN_MMAP_MAP_FAILED;
#endif
}

int32_t seen_mapped_window_lock(uint64_t window_handle) {
    SeenMappedWindowV2 *window = (SeenMappedWindowV2 *)(uintptr_t)window_handle;
    if (!window) return SEEN_MMAP_INVALID;
    if (window->locked) return SEEN_MMAP_OK;
#ifdef _WIN32
    if (!VirtualLock(window->mapping, window->mapping_length))
        return SEEN_MMAP_LOCK_FAILED;
#else
    if (mlock(window->mapping, window->mapping_length) != 0)
        return SEEN_MMAP_LOCK_FAILED;
#endif
    window->locked = true;
    return SEEN_MMAP_OK;
}

int32_t seen_mapped_window_unlock(uint64_t window_handle) {
    SeenMappedWindowV2 *window = (SeenMappedWindowV2 *)(uintptr_t)window_handle;
    if (!window) return SEEN_MMAP_INVALID;
    if (!window->locked) return SEEN_MMAP_OK;
#ifdef _WIN32
    if (!VirtualUnlock(window->mapping, window->mapping_length))
        return SEEN_MMAP_LOCK_FAILED;
#else
    if (munlock(window->mapping, window->mapping_length) != 0)
        return SEEN_MMAP_LOCK_FAILED;
#endif
    window->locked = false;
    return SEEN_MMAP_OK;
}

int32_t seen_mapped_window_bind_numa(uint64_t window_handle, int32_t node) {
    SeenMappedWindowV2 *window = (SeenMappedWindowV2 *)(uintptr_t)window_handle;
    if (!window || node < 0) return SEEN_MMAP_INVALID;
#if defined(__linux__) && defined(SYS_mbind)
    if ((uint32_t)node >= sizeof(unsigned long) * 8U)
        return SEEN_MMAP_UNSUPPORTED;
    unsigned long mask = 1UL << (uint32_t)node;
    long result = syscall(SYS_mbind, window->mapping, window->mapping_length,
        MPOL_BIND, &mask, sizeof(mask) * 8U, MPOL_MF_MOVE);
    return result == 0 ? SEEN_MMAP_OK : SEEN_MMAP_NUMA_FAILED;
#else
    (void)node;
    return SEEN_MMAP_UNSUPPORTED;
#endif
}

int32_t seen_mapped_window_close(uint64_t *window_handle) {
    if (!window_handle) return SEEN_MMAP_INVALID;
    if (*window_handle == 0) return SEEN_MMAP_OK;
    SeenMappedWindowV2 *window =
        (SeenMappedWindowV2 *)(uintptr_t)*window_handle;
    if (window->locked) {
#ifdef SEEN_RUNTIME_TESTING
        if (seen_mapped_test_unlock_failures > 0) {
            seen_mapped_test_unlock_failures--;
            return SEEN_MMAP_LOCK_FAILED;
        }
#endif
        int32_t unlock_status = seen_mapped_window_unlock(*window_handle);
        if (unlock_status != SEEN_MMAP_OK) return unlock_status;
    }
#ifdef SEEN_RUNTIME_TESTING
    if (seen_mapped_test_unmap_failures > 0) {
        seen_mapped_test_unmap_failures--;
        return SEEN_MMAP_MAP_FAILED;
    }
#endif
#ifdef _WIN32
    if (!UnmapViewOfFile(window->mapping)) return SEEN_MMAP_MAP_FAILED;
#else
    if (munmap(window->mapping, window->mapping_length) != 0)
        return SEEN_MMAP_MAP_FAILED;
#endif
    if (window->owner && window->owner->active_windows > 0)
        window->owner->active_windows--;
    seen_runtime_free_budgeted(window, sizeof(*window));
    *window_handle = 0;
    return SEEN_MMAP_OK;
}

int32_t seen_mapped_file_close(uint64_t *file_handle) {
    if (!file_handle) return SEEN_MMAP_INVALID;
    if (*file_handle == 0) return SEEN_MMAP_OK;
    SeenMappedFileV2 *file = (SeenMappedFileV2 *)(uintptr_t)*file_handle;
    if (file->active_windows != 0) return SEEN_MMAP_BUSY;
#ifdef SEEN_RUNTIME_TESTING
    if (seen_mapped_test_file_close_failures > 0) {
        seen_mapped_test_file_close_failures--;
        return SEEN_MMAP_STAT_FAILED;
    }
#endif
#ifdef _WIN32
    if (!CloseHandle(file->file)) return SEEN_MMAP_STAT_FAILED;
#else
    if (close(file->fd) != 0) return SEEN_MMAP_STAT_FAILED;
#endif
    seen_runtime_free_budgeted(file, sizeof(*file));
    *file_handle = 0;
    return SEEN_MMAP_OK;
}

// ============================================================================
// Parallel For
// ============================================================================

typedef struct {
    SeenPForBodyV2 body;
    void *env;
    SeenPForDropErrorV2 drop_error;
    int64_t start;
    int64_t end;
    int64_t first_error_index;
    int64_t first_error;
} SeenPForArgsV2;

#define SEEN_PFOR_RESOURCE_ERROR INT64_C(-7101)
#define SEEN_PFOR_THREAD_CREATE_ERROR INT64_C(-7102)
#define SEEN_PFOR_THREAD_JOIN_ERROR INT64_C(-7103)

#if defined(_MSC_VER)
static __declspec(thread) int64_t seen_pfor_depth = 0;
#else
static _Thread_local int64_t seen_pfor_depth = 0;
#endif

int64_t seen_get_num_cores(void);

#if defined(SEEN_TEST_PFOR_FAILURE_INJECTION)
static int64_t seen_pfor_test_fail_create_after = -1;
static int64_t seen_pfor_test_fail_allocations = 0;

void seen_test_parallel_for_fail_create_after(int64_t worker_index) {
    seen_pfor_test_fail_create_after = worker_index;
}

void seen_test_parallel_for_fail_allocations(int64_t enabled) {
    seen_pfor_test_fail_allocations = enabled;
}
#endif

static void seen_pfor_run_chunk_v2(SeenPForArgsV2 *a) {
    seen_pfor_depth += 1;
    for (int64_t i = a->start; i < a->end; i++) {
        int64_t error = a->body(i, a->env);
        if (error == 0) continue;

        if (a->first_error == 0) {
            a->first_error_index = i;
            a->first_error = error;
        } else if (a->drop_error) {
            a->drop_error(error);
        }
    }
    seen_pfor_depth -= 1;
}

static void* seen_pfor_worker(void* arg) {
    seen_run_thread_initializers();
    seen_pfor_run_chunk_v2((SeenPForArgsV2 *)arg);
    return NULL;
}

int64_t seen_parallel_for_v2(int64_t start, int64_t end,
                            SeenPForBodyV2 body, void *env,
                            SeenPForDropErrorV2 drop_error,
                            int64_t nthreads) {
    int64_t range = end - start;
    if (range <= 0 || !body) return 0;

    if (seen_pfor_depth > 0) {
        SeenPForArgsV2 nested = {
            body, env, drop_error, start, end, -1, 0
        };
        seen_pfor_run_chunk_v2(&nested);
        return nested.first_error;
    }

    int64_t nt = nthreads;
    if (nt <= 0) {
        nt = seen_get_num_cores();
    }
    if (nt < 1) nt = 1;
    if (nt > range) nt = range;
    if (nt > 64) nt = 64;

    if (nt == 1) {
        SeenPForArgsV2 sequential = {
            body, env, drop_error, start, end, -1, 0
        };
        seen_pfor_run_chunk_v2(&sequential);
        return sequential.first_error;
    }

    pthread_t* threads = NULL;
    SeenPForArgsV2* args = NULL;
    unsigned char* started = NULL;
#if defined(SEEN_TEST_PFOR_FAILURE_INJECTION)
    if (!seen_pfor_test_fail_allocations) {
#endif
        threads = (pthread_t*)seen_try_malloc(
            (int64_t)sizeof(pthread_t) * nt);
        args = (SeenPForArgsV2*)seen_try_calloc(
            nt, (int64_t)sizeof(SeenPForArgsV2));
        started = (unsigned char*)seen_try_calloc(nt, 1);
#if defined(SEEN_TEST_PFOR_FAILURE_INJECTION)
    }
#endif
    if (!threads || !args || !started) {
        if (threads) {
            seen_runtime_free_budgeted(threads,
                (int64_t)sizeof(pthread_t) * nt);
        }
        if (args) {
            seen_runtime_free_budgeted(args,
                (int64_t)sizeof(SeenPForArgsV2) * nt);
        }
        if (started) {
            seen_runtime_free_budgeted(started, nt);
        }
        return SEEN_PFOR_RESOURCE_ERROR;
    }
    int64_t chunk = range / nt;
    int64_t remainder = range % nt;
    int64_t cur = start;

    int64_t create_failure = 0;
    for (int64_t t = 0; t < nt; t++) {
        args[t].body = body;
        args[t].env = env;
        args[t].drop_error = drop_error;
        args[t].start = cur;
        args[t].end = cur + chunk + (t < remainder ? 1 : 0);
        args[t].first_error_index = -1;
        args[t].first_error = 0;
        cur = args[t].end;
        int create_result = -1;
#if defined(SEEN_TEST_PFOR_FAILURE_INJECTION)
        if (seen_pfor_test_fail_create_after < 0 ||
            t < seen_pfor_test_fail_create_after) {
#endif
            create_result = pthread_create(&threads[t], NULL,
                                            seen_pfor_worker, &args[t]);
#if defined(SEEN_TEST_PFOR_FAILURE_INJECTION)
        }
#endif
        if (create_result == 0) {
            started[t] = 1;
        } else {
            create_failure = 1;
            break;
        }
    }
    int64_t join_failure = 0;
    for (int64_t t = 0; t < nt; t++) {
        if (started[t] && pthread_join(threads[t], NULL) != 0) {
            join_failure = 1;
        }
    }

    if (create_failure || join_failure) {
        seen_runtime_free_budgeted(threads, (int64_t)sizeof(pthread_t) * nt);
        seen_runtime_free_budgeted(args,
            (int64_t)sizeof(SeenPForArgsV2) * nt);
        seen_runtime_free_budgeted(started, nt);
        return join_failure ? SEEN_PFOR_THREAD_JOIN_ERROR :
            SEEN_PFOR_THREAD_CREATE_ERROR;
    }

    int64_t winner_index = -1;
    int64_t winner = 0;
    for (int64_t t = 0; t < nt; t++) {
        if (args[t].first_error == 0) continue;
        if (winner == 0 || args[t].first_error_index < winner_index) {
            if (winner != 0 && drop_error) drop_error(winner);
            winner_index = args[t].first_error_index;
            winner = args[t].first_error;
        } else if (drop_error) {
            drop_error(args[t].first_error);
        }
    }
    seen_runtime_free_budgeted(threads, (int64_t)sizeof(pthread_t) * nt);
    seen_runtime_free_budgeted(args, (int64_t)sizeof(SeenPForArgsV2) * nt);
    seen_runtime_free_budgeted(started, nt);
    return winner;
}

void seen_parallel_for_fail_closed(int64_t status) {
    fprintf(stderr,
        "error: sync.parallel_for.worker: parallel worker execution failed (status=%lld)\n",
        (long long)status);
    abort();
}

typedef struct {
    int64_t (*body)(int64_t);
} SeenPForCompatEnv;

static int64_t seen_pfor_compat_body(int64_t index, void *raw_env) {
    SeenPForCompatEnv *env = (SeenPForCompatEnv *)raw_env;
    env->body(index);
    return 0;
}

void seen_parallel_for(int64_t start, int64_t end, int64_t fn_ptr,
                       int64_t nthreads) {
    SeenPForCompatEnv env = {
        (int64_t (*)(int64_t))(uintptr_t)fn_ptr
    };
    int64_t status = seen_parallel_for_v2(start, end, seen_pfor_compat_body,
                                          &env, NULL, nthreads);
    if (status != 0) seen_parallel_for_fail_closed(status);
}

// ============================================================================
// CPU Affinity
// ============================================================================

#if defined(__linux__) && !defined(_WIN32)
#include <sched.h>
#endif

int64_t seen_set_thread_affinity(int64_t core_id) {
#if defined(_WIN32)
    DWORD_PTR mask = (DWORD_PTR)1 << core_id;
    return (SetThreadAffinityMask(GetCurrentThread(), mask) != 0) ? 1 : 0;
#elif defined(__linux__) && defined(_GNU_SOURCE) && !defined(__ANDROID__)
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET((int)core_id, &cpuset);
    return (pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset) == 0) ? 1 : 0;
#else
    (void)core_id;
    return 0; // Not supported on this platform
#endif
}

int64_t seen_get_num_cores(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int64_t)si.dwNumberOfProcessors;
#elif defined(_SC_NPROCESSORS_ONLN)
    return (int64_t)sysconf(_SC_NPROCESSORS_ONLN);
#else
    return 1;
#endif
}

// ============================================================================
// Bounds Checking
// ============================================================================

void seen_bounds_check(int64_t idx, int64_t len) {
    if (idx < 0 || idx >= len) {
        fprintf(stderr, "PANIC: index out of bounds: index=%lld, length=%lld\n",
                (long long)idx, (long long)len);
        abort();
    }
}

// ============================================================================
// Integer Overflow Checking
// ============================================================================

int64_t seen_checked_add(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_add_overflow(a, b, &r)) {
        fprintf(stderr, "PANIC: integer overflow in add: %lld + %lld\n",
                (long long)a, (long long)b);
        abort();
    }
    return r;
}

int64_t seen_checked_sub(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_sub_overflow(a, b, &r)) {
        fprintf(stderr, "PANIC: integer overflow in sub: %lld - %lld\n",
                (long long)a, (long long)b);
        abort();
    }
    return r;
}

int64_t seen_checked_mul(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_mul_overflow(a, b, &r)) {
        fprintf(stderr, "PANIC: integer overflow in mul: %lld * %lld\n",
                (long long)a, (long long)b);
        abort();
    }
    return r;
}

// Wrapping (two's complement, modulo 2^64) integer arithmetic. Never traps,
// whatever the overflow mode: hashes and random generators rely on it under
// --checked too. The compiler lowers calls to these inline as plain
// add/sub/mul without nsw/nuw; these bodies serve compilers that predate the
// inline lowering. Unsigned arithmetic keeps C free of signed-overflow UB.
int64_t seen_int_wrapping_add(int64_t a, int64_t b) {
    return (int64_t)((uint64_t)a + (uint64_t)b);
}

int64_t seen_int_wrapping_sub(int64_t a, int64_t b) {
    return (int64_t)((uint64_t)a - (uint64_t)b);
}

int64_t seen_int_wrapping_mul(int64_t a, int64_t b) {
    return (int64_t)((uint64_t)a * (uint64_t)b);
}

// ============================================================================
// Pointer Arithmetic
// ============================================================================

int64_t seen_ptr_add(int64_t ptr, int64_t offset, int64_t elem_size) {
    return ptr + offset * elem_size;
}

int64_t seen_ptr_deref_i64(int64_t ptr) {
    return *(int64_t*)(uintptr_t)ptr;
}

void seen_ptr_store_i64(int64_t ptr, int64_t val) {
    *(int64_t*)(uintptr_t)ptr = val;
}

double seen_ptr_deref_f64(int64_t ptr) {
    return *(double*)(uintptr_t)ptr;
}

void seen_ptr_store_f64(int64_t ptr, double val) {
    *(double*)(uintptr_t)ptr = val;
}

int64_t seen_ptr_is_null(int64_t ptr) {
    return ptr == 0 ? 1 : 0;
}

// Typed pointer operations for C interop (fixed-width types)
int32_t seen_ptr_deref_i32(int64_t ptr) {
    return *(int32_t*)(uintptr_t)ptr;
}

void seen_ptr_store_i32(int64_t ptr, int32_t val) {
    *(int32_t*)(uintptr_t)ptr = val;
}

int16_t seen_ptr_deref_i16(int64_t ptr) {
    return *(int16_t*)(uintptr_t)ptr;
}

void seen_ptr_store_i16(int64_t ptr, int16_t val) {
    *(int16_t*)(uintptr_t)ptr = val;
}

int8_t seen_ptr_deref_i8(int64_t ptr) {
    return *(int8_t*)(uintptr_t)ptr;
}

void seen_ptr_store_i8(int64_t ptr, int8_t val) {
    *(int8_t*)(uintptr_t)ptr = val;
}

float seen_ptr_deref_f32(int64_t ptr) {
    return *(float*)(uintptr_t)ptr;
}

void seen_ptr_store_f32(int64_t ptr, float val) {
    *(float*)(uintptr_t)ptr = val;
}

// ============================================================================
// Debug Assert
// ============================================================================

void seen_debug_assert_fail(int64_t line) {
    fprintf(stderr, "PANIC: debug_assert failed at line %lld\n", (long long)line);
    abort();
}

// ============================================================================
// Derive Helpers
// ============================================================================

int64_t seen_arr_clone(int64_t src) {
    if (src == 0) return 0;
    SeenArray* srcArr = (SeenArray*)(uintptr_t)src;
    int64_t len = srcArr->len;
    int64_t cap = srcArr->cap;
    if (cap < len) cap = len;
    SeenArray* dst = (SeenArray*)seen_value_try_malloc(sizeof(SeenArray));
    if (!dst) seen_oom_abort("seen_arr_clone header", sizeof(SeenArray));
    dst->len = len;
    dst->cap = cap;
    dst->element_size = srcArr->element_size;
    if (cap > 0 && srcArr->data) {
        dst->data = Vec_alloc_data(dst, cap, srcArr->element_size,
            "seen_arr_clone data");
        if (len > 0) {
            memcpy(dst->data, srcArr->data,
                (size_t)Vec_checked_bytes(len, srcArr->element_size,
                    "seen_arr_clone copy"));
        }
    } else {
        dst->data = NULL;
    }
    return (int64_t)(uintptr_t)dst;
}

int64_t seen_hash_int(int64_t v) {
    // FNV-1a over the eight bytes of v, in memory order.
    return (int64_t)seen_fnv1a_bytes(&v, (int64_t)sizeof v);
}

int64_t seen_hash_string(SeenString s) {
    // djb2 hash over string bytes
    uint64_t hash = 5381;
    if (seen_str_ptr(&s) == NULL) return (int64_t)hash;
    for (int64_t i = 0; i < seen_str_len(s); i++) {
        hash = ((hash << 5) + hash) + (uint8_t)seen_str_ptr(&s)[i];
    }
    return (int64_t)hash;
}

int64_t seen_hash_float(double v) {
    int64_t bits;
    memcpy(&bits, &v, sizeof(double));
    return seen_hash_int(bits);
}

int64_t seen_hash_combine(int64_t h1, int64_t h2) {
    // XOR-shift combine
    uint64_t a = (uint64_t)h1;
    uint64_t b = (uint64_t)h2;
    a ^= b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2);
    return (int64_t)a;
}

int64_t seen_str_eq_derive(SeenString a, SeenString b) {
    if (seen_str_len(a) != seen_str_len(b)) return 0;
    if (seen_str_len(a) == 0) return 1;
    if (seen_str_ptr(&a) == NULL && seen_str_ptr(&b) == NULL) return 1;
    if (seen_str_ptr(&a) == NULL || seen_str_ptr(&b) == NULL) return 0;
    return memcmp(seen_str_ptr(&a), seen_str_ptr(&b), seen_str_len(a)) == 0 ? 1 : 0;
}

// ============================================================================
// Binary Serialization
// ============================================================================

typedef struct {
    uint8_t* data;
    int64_t length;
    int64_t capacity;
} SeenByteBuffer;

static SeenByteBuffer* seen_bytebuf_new(int64_t cap) {
    SeenByteBuffer* buf =
        (SeenByteBuffer*)seen_container_try_alloc(NULL, sizeof(SeenByteBuffer));
    if (!buf) seen_oom_abort("binary buffer header", sizeof(SeenByteBuffer));
    buf->length = 0;
    buf->capacity = cap > 0 ? cap : 64;
    buf->data = (uint8_t*)Vec_alloc_data(buf, buf->capacity,
        (int64_t)sizeof(uint8_t), "binary buffer data");
    return buf;
}

static void seen_bytebuf_ensure(SeenByteBuffer* buf, int64_t extra) {
    if (extra < 0 || buf->length > INT64_MAX - extra) {
        seen_oom_abort("binary buffer grow overflow", INT64_MAX);
    }
    if (buf->length + extra > buf->capacity) {
        int64_t oldCap = buf->capacity;
        if (buf->capacity > INT64_MAX / 2) {
            seen_oom_abort("binary buffer grow overflow", INT64_MAX);
        }
        int64_t newCap = buf->capacity * 2;
        if (newCap < buf->length + extra) newCap = buf->length + extra;
        if (newCap < oldCap) {
            seen_oom_abort("binary buffer grow overflow", INT64_MAX);
        }
        buf->data = (uint8_t*)Vec_realloc_data(buf, buf->data, oldCap, newCap,
            (int64_t)sizeof(uint8_t), "binary buffer data");
        buf->capacity = newCap;
    }
}

int64_t seen_binary_buffer_new(int64_t capacity) {
    return (int64_t)(uintptr_t)seen_bytebuf_new(capacity);
}

int64_t seen_binary_buffer_data(int64_t buf_handle) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    return (int64_t)(uintptr_t)buf->data;
}

int64_t seen_binary_buffer_length(int64_t buf_handle) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    return buf->length;
}

void seen_binary_write_i64(int64_t buf_handle, int64_t val) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    seen_bytebuf_ensure(buf, 8);
    memcpy(buf->data + buf->length, &val, 8);
    buf->length += 8;
}

int64_t seen_binary_read_i64(int64_t buf_handle, int64_t offset) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    int64_t val = 0;
    if (offset + 8 <= buf->length) {
        memcpy(&val, buf->data + offset, 8);
    }
    return val;
}

void seen_binary_write_f64(int64_t buf_handle, double val) {
    int64_t bits;
    memcpy(&bits, &val, 8);
    seen_binary_write_i64(buf_handle, bits);
}

double seen_binary_read_f64(int64_t buf_handle, int64_t offset) {
    int64_t bits = seen_binary_read_i64(buf_handle, offset);
    double val;
    memcpy(&val, &bits, 8);
    return val;
}

void seen_binary_write_i32(int64_t buf_handle, int32_t val) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    seen_bytebuf_ensure(buf, 4);
    memcpy(buf->data + buf->length, &val, 4);
    buf->length += 4;
}

int32_t seen_binary_read_i32(int64_t buf_handle, int64_t offset) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    int32_t val = 0;
    if (offset + 4 <= buf->length) {
        memcpy(&val, buf->data + offset, 4);
    }
    return val;
}

void seen_binary_write_str(int64_t buf_handle, SeenString s) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    // Length-prefix: 4 bytes for string length, then UTF-8 bytes
    int32_t slen = (int32_t)seen_str_len(s);
    seen_bytebuf_ensure(buf, 4 + seen_str_len(s));
    memcpy(buf->data + buf->length, &slen, 4);
    buf->length += 4;
    if (seen_str_len(s) > 0 && seen_str_ptr(&s)) {
        memcpy(buf->data + buf->length, seen_str_ptr(&s), seen_str_len(s));
        buf->length += seen_str_len(s);
    }
}

SeenString seen_binary_read_str(int64_t buf_handle, int64_t offset) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    SeenString result = {0, NULL};
    if (offset + 4 > buf->length) return result;
    int32_t slen = 0;
    memcpy(&slen, buf->data + offset, 4);
    if (slen < 0 || offset + 4 + slen > buf->length) return result;
    SeenStringShort small = { { 0 } };
    char* data = seen_string_open(&small, slen, "binary read string");
    memcpy(data, buf->data + offset + 4, slen);
    data[slen] = '\0';
    return seen_string_close(&small, data, slen);
}

// Big-endian variants
static uint64_t seen_bswap64(uint64_t v) {
    return ((v & 0xFF00000000000000ULL) >> 56) |
           ((v & 0x00FF000000000000ULL) >> 40) |
           ((v & 0x0000FF0000000000ULL) >> 24) |
           ((v & 0x000000FF00000000ULL) >> 8)  |
           ((v & 0x00000000FF000000ULL) << 8)  |
           ((v & 0x0000000000FF0000ULL) << 24) |
           ((v & 0x000000000000FF00ULL) << 40) |
           ((v & 0x00000000000000FFULL) << 56);
}

void seen_binary_write_i64_be(int64_t buf_handle, int64_t val) {
    int64_t swapped = (int64_t)seen_bswap64((uint64_t)val);
    seen_binary_write_i64(buf_handle, swapped);
}

int64_t seen_binary_read_i64_be(int64_t buf_handle, int64_t offset) {
    int64_t val = seen_binary_read_i64(buf_handle, offset);
    return (int64_t)seen_bswap64((uint64_t)val);
}

void seen_binary_write_f64_be(int64_t buf_handle, double val) {
    int64_t bits;
    memcpy(&bits, &val, 8);
    seen_binary_write_i64_be(buf_handle, bits);
}

double seen_binary_read_f64_be(int64_t buf_handle, int64_t offset) {
    int64_t bits = seen_binary_read_i64_be(buf_handle, offset);
    double val;
    memcpy(&val, &bits, 8);
    return val;
}

// ============================================================================
// Compression - RLE
// ============================================================================

int64_t seen_compress_rle(int64_t src_handle, int64_t srcLen, int64_t dst_handle, int64_t dstCap) {
    uint8_t* src = (uint8_t*)(uintptr_t)src_handle;
    uint8_t* dst = (uint8_t*)(uintptr_t)dst_handle;
    int64_t di = 0;
    int64_t si = 0;
    while (si < srcLen && di + 2 <= dstCap) {
        uint8_t val = src[si];
        int64_t count = 1;
        while (si + count < srcLen && src[si + count] == val && count < 255) {
            count++;
        }
        dst[di++] = (uint8_t)count;
        dst[di++] = val;
        si += count;
    }
    return di;
}

int64_t seen_decompress_rle(int64_t src_handle, int64_t srcLen, int64_t dst_handle, int64_t dstCap) {
    uint8_t* src = (uint8_t*)(uintptr_t)src_handle;
    uint8_t* dst = (uint8_t*)(uintptr_t)dst_handle;
    int64_t di = 0;
    int64_t si = 0;
    while (si + 1 < srcLen) {
        uint8_t count = src[si];
        uint8_t val = src[si + 1];
        for (int j = 0; j < count && di < dstCap; j++) {
            dst[di++] = val;
        }
        si += 2;
    }
    return di;
}

// ============================================================================
// JSON Builder
// ============================================================================

typedef struct {
    char* data;
    int64_t length;
    int64_t capacity;
    int fieldCount;
} SeenJsonBuilder;

int64_t seen_json_start_object(int64_t unused) {
    SeenJsonBuilder* jb =
        (SeenJsonBuilder*)seen_try_malloc(sizeof(SeenJsonBuilder));
    if (!jb) seen_oom_abort("json builder header", sizeof(SeenJsonBuilder));
    jb->capacity = 256;
    jb->data = (char*)Vec_alloc_data(jb, jb->capacity, (int64_t)sizeof(char),
        "json builder data");
    jb->data[0] = '{';
    jb->length = 1;
    jb->fieldCount = 0;
    (void)unused;
    return (int64_t)(uintptr_t)jb;
}

static void jb_ensure(SeenJsonBuilder* jb, int64_t extra) {
    if (extra < 0 || jb->length > INT64_MAX - extra) {
        seen_oom_abort("json builder grow overflow", INT64_MAX);
    }
    if (jb->length + extra >= jb->capacity) {
        int64_t oldCapacity = jb->capacity;
        if (jb->capacity > (INT64_MAX - extra) / 2) {
            seen_oom_abort("json builder grow overflow", INT64_MAX);
        }
        jb->capacity = jb->capacity * 2 + extra;
        jb->data = (char*)Vec_realloc_data(jb, jb->data, oldCapacity,
            jb->capacity, (int64_t)sizeof(char), "json builder data");
    }
}

static void jb_append(SeenJsonBuilder* jb, const char* s, int64_t len) {
    jb_ensure(jb, len);
    memcpy(jb->data + jb->length, s, len);
    jb->length += len;
}

static void jb_append_str(SeenJsonBuilder* jb, const char* s) {
    jb_append(jb, s, strlen(s));
}

static void jb_write_key(SeenJsonBuilder* jb, SeenString key) {
    if (jb->fieldCount > 0) {
        jb_append_str(jb, ", ");
    }
    jb_append_str(jb, "\"");
    if (seen_str_ptr(&key) && seen_str_len(key) > 0) {
        jb_append(jb, seen_str_ptr(&key), seen_str_len(key));
    }
    jb_append_str(jb, "\": ");
    jb->fieldCount++;
}

static const char* seen_json_skip_ws_ptr(const char* p, const char* end) {
    while (p < end && isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

static SeenString seen_json_trim_slice(const char* start, const char* end) {
    SeenString empty = {0, ""};
    if (!start || !end || start >= end) {
        return empty;
    }
    while (start < end && isspace((unsigned char)*start)) {
        start++;
    }
    while (end > start && isspace((unsigned char)*(end - 1))) {
        end--;
    }
    SeenString result = {(int64_t)(end - start), (char*)start};
    return result;
}

static const char* seen_json_skip_string_ptr(const char* p, const char* end) {
    if (!p || p >= end || *p != '"') {
        return p;
    }
    p++;
    while (p < end) {
        if (*p == '\\') {
            p++;
            if (p < end) {
                p++;
            }
            continue;
        }
        if (*p == '"') {
            return p + 1;
        }
        p++;
    }
    return end;
}

static const char* seen_json_skip_container_ptr(const char* p, const char* end, char open_ch, char close_ch) {
    if (!p || p >= end || *p != open_ch) {
        return p;
    }
    int depth = 0;
    while (p < end) {
        if (*p == '"') {
            p = seen_json_skip_string_ptr(p, end);
            continue;
        }
        if (*p == open_ch) {
            depth++;
            p++;
            continue;
        }
        if (*p == close_ch) {
            depth--;
            p++;
            if (depth == 0) {
                return p;
            }
            continue;
        }
        p++;
    }
    return end;
}

static const char* seen_json_skip_value_ptr(const char* p, const char* end) {
    p = seen_json_skip_ws_ptr(p, end);
    if (!p || p >= end) {
        return end;
    }
    if (*p == '"') {
        return seen_json_skip_string_ptr(p, end);
    }
    if (*p == '{') {
        return seen_json_skip_container_ptr(p, end, '{', '}');
    }
    if (*p == '[') {
        return seen_json_skip_container_ptr(p, end, '[', ']');
    }
    while (p < end &&
           *p != ',' &&
           *p != '}' &&
           *p != ']' &&
           !isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

SeenString seen_json_object_get(SeenString json, SeenString key) {
    SeenString empty = {0, ""};
    if (!seen_str_ptr(&json) || seen_str_len(json) <= 0 || !seen_str_ptr(&key) || seen_str_len(key) <= 0) {
        return empty;
    }

    const char* start = seen_str_ptr(&json);
    const char* end = seen_str_ptr(&json) + seen_str_len(json);
    const char* p = seen_json_skip_ws_ptr(start, end);
    if (p >= end || *p != '{') {
        return empty;
    }
    p++;

    while (p < end) {
        p = seen_json_skip_ws_ptr(p, end);
        if (p >= end || *p == '}') {
            return empty;
        }
        if (*p != '"') {
            return empty;
        }

        const char* key_start = p + 1;
        const char* scan = key_start;
        int has_escape = 0;
        while (scan < end) {
            if (*scan == '\\') {
                has_escape = 1;
                scan++;
                if (scan < end) {
                    scan++;
                }
                continue;
            }
            if (*scan == '"') {
                break;
            }
            scan++;
        }
        if (scan >= end) {
            return empty;
        }

        const char* key_end = scan;
        p = scan + 1;
        p = seen_json_skip_ws_ptr(p, end);
        if (p >= end || *p != ':') {
            return empty;
        }
        p++;

        const char* value_start = seen_json_skip_ws_ptr(p, end);
        const char* value_end = seen_json_skip_value_ptr(value_start, end);
        if (!has_escape &&
            (key_end - key_start) == seen_str_len(key) &&
            memcmp(key_start, seen_str_ptr(&key), (size_t)seen_str_len(key)) == 0) {
            SeenString slice = seen_json_trim_slice(value_start, value_end);
            if (seen_string_rc_active() && seen_str_len(slice) > 0 && seen_str_ptr(&slice)) {
                return seen_runtime_copy_string_slice(seen_str_ptr(&slice), seen_str_len(slice),
                    "seen_json_object_get");
            }
            return slice;
        }

        p = seen_json_skip_ws_ptr(value_end, end);
        if (p < end && *p == ',') {
            p++;
            continue;
        }
        if (p < end && *p == '}') {
            return empty;
        }
    }

    return empty;
}

int64_t seen_json_decode_int(SeenString raw) {
    if (!seen_str_ptr(&raw) || seen_str_len(raw) <= 0) {
        return 0;
    }
    SeenString trimmed = seen_json_trim_slice(seen_str_ptr(&raw), seen_str_ptr(&raw) + seen_str_len(raw));
    if (!seen_str_ptr(&trimmed) || seen_str_len(trimmed) <= 0) {
        return 0;
    }
    char* cstr = seen_str_to_cstr(trimmed);
    if (!cstr) {
        return 0;
    }
    int64_t result = strtoll(cstr, NULL, 10);
    free(cstr);
    return result;
}

double seen_json_decode_float(SeenString raw) {
    if (!seen_str_ptr(&raw) || seen_str_len(raw) <= 0) {
        return 0.0;
    }
    SeenString trimmed = seen_json_trim_slice(seen_str_ptr(&raw), seen_str_ptr(&raw) + seen_str_len(raw));
    if (!seen_str_ptr(&trimmed) || seen_str_len(trimmed) <= 0) {
        return 0.0;
    }
    char* cstr = seen_str_to_cstr(trimmed);
    if (!cstr) {
        return 0.0;
    }
    double result = strtod(cstr, NULL);
    free(cstr);
    return result;
}

SeenString seen_json_decode_string(SeenString raw) {
    SeenString empty = {0, ""};
    if (!seen_str_ptr(&raw) || seen_str_len(raw) < 2) {
        return empty;
    }
    SeenString trimmed = seen_json_trim_slice(seen_str_ptr(&raw), seen_str_ptr(&raw) + seen_str_len(raw));
    if (seen_str_len(trimmed) < 2 || seen_str_ptr(&trimmed)[0] != '"' || seen_str_ptr(&trimmed)[seen_str_len(trimmed) - 1] != '"') {
        return empty;
    }

    char* out = seen_string_alloc_chars(seen_str_len(trimmed) - 2,
        "seen_json_decode_string");

    int64_t out_len = 0;
    for (int64_t i = 1; i < seen_str_len(trimmed) - 1; i++) {
        char ch = seen_str_ptr(&trimmed)[i];
        if (ch == '\\' && i + 1 < seen_str_len(trimmed) - 1) {
            i++;
            char esc = seen_str_ptr(&trimmed)[i];
            switch (esc) {
                case '"': out[out_len++] = '"'; break;
                case '\\': out[out_len++] = '\\'; break;
                case '/': out[out_len++] = '/'; break;
                case 'b': out[out_len++] = '\b'; break;
                case 'f': out[out_len++] = '\f'; break;
                case 'n': out[out_len++] = '\n'; break;
                case 'r': out[out_len++] = '\r'; break;
                case 't': out[out_len++] = '\t'; break;
                case 'u':
                    if (i + 4 < seen_str_len(trimmed) - 1) {
                        i += 4;
                    }
                    out[out_len++] = '?';
                    break;
                default:
                    out[out_len++] = esc;
                    break;
            }
        } else {
            out[out_len++] = ch;
        }
    }

    out[out_len] = '\0';
    return seen_string_owned_result(out, seen_str_len(trimmed) - 2, out_len,
        "seen_json_decode_string");
}

// The shortest decimal text that reads back as the same double; null for NaN
// and the infinities, which JSON cannot hold.
SeenString seen_json_encode_float(double value) {
    char buf[40];
    if (!isfinite(value)) return seen_runtime_copy_string_slice("null", 4, "seen_json_encode_float");
    for (int digits = 15; digits <= 17; digits++) {
        snprintf(buf, sizeof buf, "%.*g", digits, value);
        if (strtod(buf, NULL) == value) break;
    }
    return seen_runtime_copy_string_slice(buf, (int64_t)strlen(buf), "seen_json_encode_float");
}

int64_t seen_json_decode_bool(SeenString raw) {
    if (!seen_str_ptr(&raw) || seen_str_len(raw) <= 0) {
        return 0;
    }
    SeenString trimmed = seen_json_trim_slice(seen_str_ptr(&raw), seen_str_ptr(&raw) + seen_str_len(raw));
    if (seen_str_len(trimmed) == 4 && memcmp(seen_str_ptr(&trimmed), "true", 4) == 0) {
        return 1;
    }
    return 0;
}

void seen_json_key_int(int64_t jb_handle, SeenString key, int64_t val) {
    SeenJsonBuilder* jb = (SeenJsonBuilder*)(uintptr_t)jb_handle;
    jb_write_key(jb, key);
    char buf[32];
    int len = seen_sb_format_i64(buf, val);
    jb_append(jb, buf, len);
}

void seen_json_key_str(int64_t jb_handle, SeenString key, SeenString val) {
    SeenJsonBuilder* jb = (SeenJsonBuilder*)(uintptr_t)jb_handle;
    jb_write_key(jb, key);
    jb_append_str(jb, "\"");
    if (seen_str_ptr(&val) && seen_str_len(val) > 0) {
        jb_append(jb, seen_str_ptr(&val), seen_str_len(val));
    }
    jb_append_str(jb, "\"");
}

void seen_json_key_float(int64_t jb_handle, SeenString key, double val) {
    SeenJsonBuilder* jb = (SeenJsonBuilder*)(uintptr_t)jb_handle;
    jb_write_key(jb, key);
    char buf[64];
    int len = snprintf(buf, sizeof(buf), "%.17g", val);
    jb_append(jb, buf, len);
}

void seen_json_key_bool(int64_t jb_handle, SeenString key, int64_t val) {
    SeenJsonBuilder* jb = (SeenJsonBuilder*)(uintptr_t)jb_handle;
    jb_write_key(jb, key);
    if (val) {
        jb_append_str(jb, "true");
    } else {
        jb_append_str(jb, "false");
    }
}

void seen_json_key_null(int64_t jb_handle, SeenString key) {
    SeenJsonBuilder* jb = (SeenJsonBuilder*)(uintptr_t)jb_handle;
    jb_write_key(jb, key);
    jb_append_str(jb, "null");
}

SeenString seen_json_end_object(int64_t jb_handle) {
    SeenJsonBuilder* jb = (SeenJsonBuilder*)(uintptr_t)jb_handle;
    jb_append_str(jb, "}");
    SeenString result = seen_runtime_copy_string_slice(jb->data, jb->length,
        "seen_json_end_object");
    seen_runtime_free_budgeted(jb->data, jb->capacity);
    seen_runtime_free_budgeted(jb, (int64_t)sizeof(SeenJsonBuilder));
    return result;
}

// ============================================================================
// Packet Runtime
// ============================================================================

void seen_packet_write_header(int64_t buf_handle, int32_t id, int32_t len) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    seen_bytebuf_ensure(buf, 8);
    memcpy(buf->data + buf->length, &id, 4);
    buf->length += 4;
    memcpy(buf->data + buf->length, &len, 4);
    buf->length += 4;
}

int64_t seen_packet_read_header(int64_t buf_handle, int64_t offset) {
    SeenByteBuffer* buf = (SeenByteBuffer*)(uintptr_t)buf_handle;
    if (offset + 8 > buf->length) return 0;
    int32_t id = 0, len = 0;
    memcpy(&id, buf->data + offset, 4);
    memcpy(&len, buf->data + offset + 4, 4);
    // Pack id in upper 32 bits, len in lower 32
    return ((int64_t)id << 32) | ((int64_t)(uint32_t)len);
}

// ============================================================================
// Safety Runtime
// ============================================================================

void seen_null_assign_warning(SeenString name, int64_t line) {
    if (seen_str_ptr(&name) && seen_str_len(name) > 0) {
        fprintf(stderr, "[null-safety] Warning: assigning null to non-optional '%.*s' at line %lld\n",
                (int)seen_str_len(name), seen_str_ptr(&name), (long long)line);
    } else {
        fprintf(stderr, "[null-safety] Warning: assigning null to non-optional variable at line %lld\n",
                (long long)line);
    }
}

// FEL-3121: a null object handle was about to be dereferenced. The compiler
// emits the compare; this cold function only reports and stops the program.
// kind: 1 = field access, 2 = method call, 3 = indexing.
__attribute__((noreturn, cold))
void seen_null_deref_panic(const char* module, int64_t line, int64_t kind) {
    const char* what = "use";
    if (kind == 1) what = "field access";
    else if (kind == 2) what = "method call";
    else if (kind == 3) what = "indexing";
    fprintf(stderr, "PANIC: null dereference: %s on a null object at %s:%lld\n",
            what, module ? module : "unknown", (long long)line);
    fflush(stderr);
    abort();
}

// FEL-3121: --panic-on-overflow for operations without a dedicated checked
// helper. kind: 1 add, 2 sub, 3 mul, 4 neg, 5 abs, 6 shift amount.
__attribute__((noreturn, cold))
void seen_panic_overflow_kind(int64_t kind, int64_t left, int64_t right) {
    switch (kind) {
    case 1: fprintf(stderr, "PANIC: integer overflow in add: %lld + %lld\n", (long long)left, (long long)right); break;
    case 2: fprintf(stderr, "PANIC: integer overflow in sub: %lld - %lld\n", (long long)left, (long long)right); break;
    case 3: fprintf(stderr, "PANIC: integer overflow in mul: %lld * %lld\n", (long long)left, (long long)right); break;
    case 4: fprintf(stderr, "PANIC: integer overflow in neg: -(%lld)\n", (long long)left); break;
    case 5: fprintf(stderr, "PANIC: integer overflow in abs: abs(%lld)\n", (long long)left); break;
    case 6: fprintf(stderr, "PANIC: shift amount out of range: %lld shifted by %lld\n", (long long)left, (long long)right); break;
    default: fprintf(stderr, "PANIC: integer overflow\n"); break;
    }
    fflush(stderr);
    abort();
}

// FEL-3121: integer division or remainder by zero stops the program instead
// of being undefined.
__attribute__((noreturn, cold))
void seen_div_zero_panic(const char* module, int64_t line) {
    fprintf(stderr, "PANIC: integer division by zero at %s:%lld\n",
            module ? module : "unknown", (long long)line);
    fflush(stderr);
    abort();
}

void seen_use_after_move(SeenString name) {
    if (seen_str_ptr(&name) && seen_str_len(name) > 0) {
        fprintf(stderr, "PANIC: use after move of '%.*s'\n", (int)seen_str_len(name), seen_str_ptr(&name));
    } else {
        fprintf(stderr, "PANIC: use after move\n");
    }
    abort();
}

static int64_t seen_stack_base = 0;
static int64_t seen_stack_limit = 8 * 1024 * 1024; // 8MB default

void seen_stack_init(int64_t base) {
    seen_stack_base = base;
}

int64_t seen_stack_check(int64_t sp) {
    if (seen_stack_base == 0) return 1; // not initialized, OK
    int64_t used = seen_stack_base - sp;
    if (used < 0) used = -used;
    return (used < seen_stack_limit) ? 1 : 0;
}

void seen_stack_overflow_panic(void) {
    fprintf(stderr, "PANIC: stack overflow detected\n");
    abort();
}

// ============================================================================
// Main wrapper
// ============================================================================

// ============================================================================
// SmallVec — inline storage with heap fallback
// ============================================================================

int64_t seen_small_vec_new(int64_t inline_capacity) {
    SeenSmallVec *sv = (SeenSmallVec *)seen_container_try_alloc(NULL, sizeof(SeenSmallVec));
    if (!sv) return 0;
    sv->data = NULL;
    memset(sv->inline_buf, 0, sizeof(sv->inline_buf));
    sv->length = 0;
    sv->inline_cap = (inline_capacity > 8) ? 8 : inline_capacity;
    sv->capacity = sv->inline_cap;
    return (int64_t)sv;
}

static void sv_ensure_capacity(SeenSmallVec *sv, int64_t needed) {
    if (needed <= sv->capacity) return;
    int64_t new_cap = sv->capacity * 2;
    if (new_cap < needed) new_cap = needed;
    if (new_cap <= 0 || new_cap > INT64_MAX / (int64_t)sizeof(int64_t)) {
        seen_oom_abort("SmallVec capacity overflow", new_cap);
    }
    int64_t new_bytes = new_cap * (int64_t)sizeof(int64_t);
    if (sv->data == NULL) {
        // Transition from inline to heap
        sv->data = (int64_t *)seen_container_try_alloc(sv, new_bytes);
        if (!sv->data) seen_oom_abort("SmallVec heap storage", new_bytes);
        // Copy inline data to heap
        for (int64_t i = 0; i < sv->length; i++) {
            sv->data[i] = sv->inline_buf[i];
        }
    } else {
        int64_t old_bytes = sv->capacity * (int64_t)sizeof(int64_t);
        int64_t* grown = (int64_t *)seen_container_try_realloc(sv,
            sv->data, old_bytes, new_bytes);
        if (!grown) seen_oom_abort("SmallVec heap growth", new_bytes);
        sv->data = grown;
    }
    sv->capacity = new_cap;
}

/* Destroy a SmallVec and any spilled storage. A no-op in a routed region. */
void seen_small_vec_free(int64_t handle) {
    SeenSmallVec *sv = (SeenSmallVec *)(uintptr_t)handle;
    if (!sv || seen_container_in_region(sv)) return;
    if (sv->data) {
        seen_runtime_free_budgeted(sv->data, sv->capacity * (int64_t)sizeof(int64_t));
    }
    seen_runtime_free_budgeted(sv, (int64_t)sizeof(SeenSmallVec));
}

static int64_t *sv_get_ptr(SeenSmallVec *sv) {
    return sv->data ? sv->data : sv->inline_buf;
}

void seen_small_vec_push_i64(int64_t handle, int64_t value) {
    SeenSmallVec *sv = (SeenSmallVec *)handle;
    if (!sv) return;
    sv_ensure_capacity(sv, sv->length + 1);
    int64_t *buf = sv_get_ptr(sv);
    buf[sv->length] = value;
    sv->length++;
}

void seen_small_vec_push_f64(int64_t handle, int64_t value) {
    seen_small_vec_push_i64(handle, value); // f64 stored as i64 bits
}

void seen_small_vec_push_str(int64_t handle, int64_t value) {
    seen_small_vec_push_i64(handle, value); // string handle is i64
}

int64_t seen_small_vec_get_i64(int64_t handle, int64_t index) {
    SeenSmallVec *sv = (SeenSmallVec *)handle;
    if (sv) SEEN_BOUNDS_STRICT_CHECK("SmallVec", index, sv->length);
    if (!sv || index < 0 || index >= sv->length) return 0;
    int64_t *buf = sv_get_ptr(sv);
    return buf[index];
}

int64_t seen_small_vec_get_f64(int64_t handle, int64_t index) {
    return seen_small_vec_get_i64(handle, index);
}

int64_t seen_small_vec_get_str(int64_t handle, int64_t index) {
    return seen_small_vec_get_i64(handle, index);
}

int64_t seen_small_vec_length(int64_t handle) {
    SeenSmallVec *sv = (SeenSmallVec *)handle;
    if (!sv) return 0;
    return sv->length;
}

void seen_small_vec_clear(int64_t handle) {
    SeenSmallVec *sv = (SeenSmallVec *)handle;
    if (!sv) return;
    sv->length = 0;
    // If on heap, free and go back to inline
    if (sv->data) {
        seen_runtime_free_budgeted(sv->data,
            sv->capacity * (int64_t)sizeof(int64_t));
        sv->data = NULL;
        sv->capacity = sv->inline_cap;
    }
}

// ============================================================================
// Stub functions for game engine features not yet fully implemented in runtime.
// These prevent link failures when the compiler generates references to them.
// ============================================================================
#include <string.h>

#define SEEN_BOOTSTRAP_WEAK SEEN_WEAK

SEEN_BOOTSTRAP_WEAK int64_t seen_packed_chunk_create(int64_t size) {
    if (size <= 0 || size > INT64_MAX - (int64_t)sizeof(int64_t)) return 0;
    int64_t total = size + (int64_t)sizeof(int64_t);
    int64_t* base = (int64_t*)seen_try_calloc(1, total);
    if (!base) return 0;
    *base = total;
    return (int64_t)(base + 1);
}
SEEN_BOOTSTRAP_WEAK void seen_packed_chunk_free(int64_t ptr) {
    if (!ptr) return;
    int64_t* base = ((int64_t*)ptr) - 1;
    seen_runtime_free_budgeted(base, *base);
}
SEEN_BOOTSTRAP_WEAK int64_t seen_packed_chunk_get(int64_t ptr, int64_t idx) { return ((int64_t*)ptr)[idx]; }
SEEN_BOOTSTRAP_WEAK void seen_packed_chunk_set(int64_t ptr, int64_t idx, int64_t val) { ((int64_t*)ptr)[idx] = val; }
SEEN_BOOTSTRAP_WEAK int64_t seen_rle_compress(int64_t data, int64_t len) { (void)data; (void)len; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_rle_decompress(int64_t data, int64_t len) { (void)data; (void)len; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_rle_free(int64_t ptr) { free((void*)ptr); }
SEEN_BOOTSTRAP_WEAK int64_t seen_chunk_brick_from_packed(int64_t p, int64_t s) { (void)p; (void)s; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_chunk_brick_from_rle(int64_t p, int64_t s) { (void)p; (void)s; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_chunk_brick_load(int64_t p) { (void)p; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_chunk_brick_free(int64_t p) { (void)p; }
void seen_quality_log(int64_t level, int64_t msg_ptr, int64_t msg_len) { (void)level; (void)msg_ptr; (void)msg_len; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_physical_device_timestamp_period(void) { return 0; }
SEEN_WEAK int64_t seen_vk_create_query_pool(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_WEAK void seen_vk_cmd_write_timestamp(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }

// Hearton engine string helpers (SeenString already typedef'd above)
SeenString hearton_int_to_str(int64_t val) {
    char buf[32]; int n = snprintf(buf, sizeof(buf), "%ld", (long)val);
    SeenStringShort small = { { 0 } };
    char* s = seen_string_open(&small, n, "hearton_int_to_str");
    memcpy(s, buf, (size_t)n + 1);
    return seen_string_close(&small, s, n);
}
SeenString hearton_float_to_str(double val) {
    char buf[64]; int n = snprintf(buf, sizeof(buf), "%.6f", val);
    SeenStringShort small = { { 0 } };
    char* s = seen_string_open(&small, n, "hearton_float_to_str");
    memcpy(s, buf, (size_t)n + 1);
    return seen_string_close(&small, s, n);
}
int64_t seen_string_contains(int64_t s_len, char* s_data, int64_t sub_len, char* sub_data) {
    if (sub_len == 0) return 1;
    if (s_len < sub_len) return 0;
    for (int64_t i = 0; i <= s_len - sub_len; i++) {
        if (memcmp(s_data + i, sub_data, sub_len) == 0) return 1;
    }
    return 0;
}
int64_t seen_string_token_count(int64_t s_len, char* s_data, int64_t d_len, char* d_data) {
    (void)d_len; if (s_len == 0) return 0;
    int64_t count = 1;
    for (int64_t i = 0; i < s_len; i++) {
        if (s_data[i] == d_data[0]) count++;
    }
    return count;
}
SeenString seen_string_token(int64_t s_len, char* s_data, int64_t d_len, char* d_data, int64_t idx) {
    (void)d_len; int64_t start = 0, cur = 0;
    for (int64_t i = 0; i < s_len && cur < idx; i++) {
        if (s_data[i] == d_data[0]) { start = i + 1; cur++; }
    }
    int64_t end = s_len;
    for (int64_t i = start; i < s_len; i++) {
        if (s_data[i] == d_data[0]) { end = i; break; }
    }
    int64_t len = end - start;
    SeenStringShort small = { { 0 } };
    char* r = seen_string_open(&small, len, "seen_string_token");
    memcpy(r, s_data + start, (size_t)len);
    r[len] = 0;
    return seen_string_close(&small, r, len);
}

// ==========================================================================
// Game engine runtime stubs — referenced by compiler's game engine modules
// These are placeholder implementations for bootstrap builds where the full
// game engine libraries (SDL, Vulkan, voxel, property) are not available.
// ==========================================================================

SEEN_BOOTSTRAP_WEAK int64_t seen_chunk_brick_alloc(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_chunk_brick_set(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_packed_chunk_fill(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_prop_log(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_prop_warn(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_console_print(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK double seen_string_to_float(int64_t len, char* data) { (void)len; (void)data; return 0.0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_string_to_int(int64_t len, char* data) { (void)len; (void)data; return 0; }
SEEN_BOOTSTRAP_WEAK double seen_math_positive_infinity(void) { return INFINITY; }
SEEN_BOOTSTRAP_WEAK double seen_math_negative_infinity(void) { return -INFINITY; }
SEEN_BOOTSTRAP_WEAK double seen_math_nan(void) { return NAN; }

typedef double (*SeenUnaryMathFn)(double);
typedef double (*SeenBinaryMathFn)(double, double);

#if defined(_WIN32)
#define SEEN_LIBM_UNARY_WRAPPER(seen_name, libm_name) \
    SEEN_BOOTSTRAP_WEAK double seen_name(double x) { return libm_name(x); }
#define SEEN_LIBM_BINARY_WRAPPER(seen_name, libm_name) \
    SEEN_BOOTSTRAP_WEAK double seen_name(double x, double y) { return libm_name(x, y); }
#else
static void* seen_resolve_libm_symbol(const char* name) {
    void* symbol = NULL;
#if defined(__GLIBC__)
    symbol = dlvsym(RTLD_NEXT, name, "GLIBC_2.2.5");
#endif
    if (!symbol) {
        symbol = dlsym(RTLD_NEXT, name);
    }
#if defined(__APPLE__)
    if (!symbol) {
        void* handle = dlopen("/usr/lib/libSystem.B.dylib", RTLD_LAZY | RTLD_LOCAL);
        if (handle) {
            symbol = dlsym(handle, name);
        }
    }
#else
    if (!symbol) {
        void* handle = dlopen("libm.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (!handle) {
            handle = dlopen("libm.so", RTLD_LAZY | RTLD_LOCAL);
        }
        if (handle) {
            symbol = dlsym(handle, name);
        }
    }
#endif
    if (!symbol) {
        fprintf(stderr, "Seen runtime: unable to resolve libm symbol '%s'\n", name);
        abort();
    }
    return symbol;
}

#define SEEN_LIBM_UNARY_WRAPPER(seen_name, libm_name) \
    SEEN_BOOTSTRAP_WEAK double seen_name(double x) { \
        static SeenUnaryMathFn fn = NULL; \
        if (!fn) { \
            fn = (SeenUnaryMathFn)seen_resolve_libm_symbol(#libm_name); \
        } \
        return fn(x); \
    }

#define SEEN_LIBM_BINARY_WRAPPER(seen_name, libm_name) \
    SEEN_BOOTSTRAP_WEAK double seen_name(double x, double y) { \
        static SeenBinaryMathFn fn = NULL; \
        if (!fn) { \
            fn = (SeenBinaryMathFn)seen_resolve_libm_symbol(#libm_name); \
        } \
        return fn(x, y); \
    }
#endif

SEEN_LIBM_UNARY_WRAPPER(seen_math_sqrt, sqrt)
SEEN_LIBM_UNARY_WRAPPER(seen_math_sin, sin)
SEEN_LIBM_UNARY_WRAPPER(seen_math_cos, cos)
SEEN_LIBM_UNARY_WRAPPER(seen_math_tan, tan)
SEEN_LIBM_UNARY_WRAPPER(seen_math_asin, asin)
SEEN_LIBM_UNARY_WRAPPER(seen_math_acos, acos)
SEEN_LIBM_UNARY_WRAPPER(seen_math_atan, atan)
SEEN_LIBM_BINARY_WRAPPER(seen_math_atan2, atan2)
SEEN_LIBM_UNARY_WRAPPER(seen_math_floor, floor)
SEEN_LIBM_UNARY_WRAPPER(seen_math_ceil, ceil)
SEEN_LIBM_BINARY_WRAPPER(seen_math_pow, pow)
SEEN_LIBM_UNARY_WRAPPER(seen_math_exp, exp)
SEEN_LIBM_UNARY_WRAPPER(seen_math_exp2, exp2)
SEEN_LIBM_UNARY_WRAPPER(seen_math_log, log)
SEEN_LIBM_UNARY_WRAPPER(seen_math_log2, log2)
SEEN_LIBM_UNARY_WRAPPER(seen_math_log10, log10)
SEEN_LIBM_BINARY_WRAPPER(seen_math_fmod, fmod)
SEEN_LIBM_UNARY_WRAPPER(seen_math_cbrt, cbrt)
SEEN_LIBM_BINARY_WRAPPER(seen_math_hypot, hypot)
SEEN_LIBM_UNARY_WRAPPER(seen_math_sinh, sinh)
SEEN_LIBM_UNARY_WRAPPER(seen_math_cosh, cosh)
SEEN_LIBM_UNARY_WRAPPER(seen_math_tanh, tanh)
SEEN_LIBM_UNARY_WRAPPER(seen_math_round, round)
SEEN_LIBM_UNARY_WRAPPER(seen_math_asinh, asinh)
SEEN_LIBM_UNARY_WRAPPER(seen_math_acosh, acosh)
SEEN_LIBM_UNARY_WRAPPER(seen_math_atanh, atanh)
SEEN_LIBM_BINARY_WRAPPER(seen_math_copysign, copysign)

int64_t seen_math_popcount_i64(int64_t x) {
    return (int64_t)__builtin_popcountll((unsigned long long)x);
}

int64_t seen_math_clz_i64(int64_t x) {
    unsigned long long value = (unsigned long long)x;
    if (value == 0ULL) return 64;
    return (int64_t)__builtin_clzll(value);
}

int64_t seen_math_ctz_i64(int64_t x) {
    unsigned long long value = (unsigned long long)x;
    if (value == 0ULL) return 64;
    return (int64_t)__builtin_ctzll(value);
}

int64_t seen_math_rotate_left_i64(int64_t x, int64_t shift) {
    unsigned long long value = (unsigned long long)x;
    unsigned int amount = (unsigned int)(shift & 63);
    if (amount == 0) return x;
    return (int64_t)((value << amount) | (value >> (64U - amount)));
}

int64_t seen_math_rotate_right_i64(int64_t x, int64_t shift) {
    unsigned long long value = (unsigned long long)x;
    unsigned int amount = (unsigned int)(shift & 63);
    if (amount == 0) return x;
    return (int64_t)((value >> amount) | (value << (64U - amount)));
}

int64_t seen_math_byteswap_i64(int64_t x) {
    return (int64_t)__builtin_bswap64((unsigned long long)x);
}

SEEN_BOOTSTRAP_WEAK double seen_parse_float_range(SeenString text, int64_t start, int64_t end) {
    if (seen_str_len(text) < 0 || (seen_str_len(text) > 0 && !seen_str_ptr(&text)) || start < 0 ||
        end < start || end > seen_str_len(text)) {
        return NAN;
    }

    int64_t len = end - start;
    if (len <= 0 || len == INT64_MAX) return NAN;

    char stack_buf[128];
    char* buf = stack_buf;
    bool heap = false;
    if (len >= (int64_t)sizeof(stack_buf)) {
        buf = (char*)seen_try_malloc(len + 1);
        if (!buf) seen_oom_abort("parse float buffer", len + 1);
        heap = true;
    }

    memcpy(buf, seen_str_ptr(&text) + start, (size_t)len);
    buf[len] = 0;
    char* parse_end = NULL;
    errno = 0;
    double value = strtod(buf, &parse_end);
    /* ERANGE also reports rounded, nonzero subnormals. Preserve those finite
     * results, including a value rounded up to DBL_MIN, without admitting
     * overflow clamped to DBL_MAX or nonzero input rounded down to zero. */
    bool in_range = errno != ERANGE ||
        (value != 0.0 && fabs(value) <= DBL_MIN);
    bool valid = in_range && parse_end == buf + len && isfinite(value);

    if (heap) {
        free(buf);
        seen_memory_release_reservation(len + 1);
    }
    return valid ? value : NAN;
}
SEEN_BOOTSTRAP_WEAK int64_t seen_string_starts_with(int64_t s_len, char* s_data, int64_t p_len, char* p_data) {
    (void)s_len; (void)s_data; (void)p_len; (void)p_data; return 0;
}

// SDL stubs
SEEN_WEAK int64_t seen_sdl_init(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_create_window_vulkan(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_alloc_event_buffer(void) { return 0; }
SEEN_WEAK void seen_sdl_set_relative_mouse(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK int64_t SDL_SetRelativeMouseMode(int64_t enabled) { (void)enabled; return 0; }

// Vulkan stubs
SEEN_WEAK int64_t seen_vk_create_instance(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_surface(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_pick_physical_device(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_logical_device(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_graphics_queue(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_present_queue(int64_t a) { (void)a; return 0; }
SEEN_WEAK int64_t seen_vk_create_swapchain(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_swapchain_image_count(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_swapchain_image_views(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_render_pass(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_framebuffers(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_WEAK int64_t seen_vk_create_command_pool(int64_t a) { (void)a; return 0; }
SEEN_WEAK int64_t seen_vk_allocate_command_buffers(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_WEAK int64_t seen_vk_create_semaphore(int64_t a) { (void)a; return 0; }
SEEN_WEAK int64_t seen_vk_create_fence(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_depth_resources(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_depth_image(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_depth_image_view(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_buffer(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_allocate_memory(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_sampler_shadow(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_texture_atlas_from_png(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_texture_atlas_get_sampler(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_texture_atlas_get_view(int64_t a) { (void)a; return 0; }

// HeartOn engine stubs
SEEN_BOOTSTRAP_WEAK int64_t hearton_split_comma(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t hearton_read_file_line(int64_t a, int64_t b) { (void)a; (void)b; return 0; }

// String utility stubs
typedef struct { int64_t len; char* data; } SeenStringStub;
SEEN_BOOTSTRAP_WEAK SeenStringStub seen_string_substring(int64_t s_len, char* s_data, int64_t start, int64_t end) {
    (void)s_len; (void)s_data; (void)start; (void)end;
    SeenStringStub r = {0, ""};
    return r;
}

// Additional stubs (batch 2)
SEEN_BOOTSTRAP_WEAK void seen_debug_log(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_perf_log_detailed(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_perf_set_title_ext(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_perf_set_title_msg(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_console_poll_line(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_audio_write_samples(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_audio_destroy(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_get_ticks_ns(void) { return 0; }
SEEN_WEAK void seen_sdl_show_window(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_depth_only_render_pass(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_offscreen_render_pass(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_depth_resources_sampled(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_depth_framebuffer(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_depth_pack_get_view(int64_t a) { (void)a; return 0; }
SEEN_WEAK int64_t seen_vk_create_descriptor_pool(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_WEAK int64_t seen_vk_create_descriptor_set_layout(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_pipeline_layout_ext(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_WEAK int64_t seen_vk_allocate_descriptor_set(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_WEAK void seen_vk_update_descriptor_set_buffer(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }
SEEN_WEAK void seen_vk_update_descriptor_set_image(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }

// ==========================================================================
// Comprehensive stubs for bootstrap builds — Vulkan, SDL, voxel, audio, etc.
// These prevent link failures when the frozen compiler generates references
// to game engine symbols that aren't needed for the compiler itself.
// ==========================================================================

// --- Raw Vulkan API stubs (normally provided by -lvulkan) ---
// Keep these opt-in for bootstrap-only builds. Exporting them from the default
// runtime object can shadow the real Vulkan loader in user projects.
#ifdef SEEN_ENABLE_BOOTSTRAP_RAW_VULKAN_STUBS
SEEN_WEAK int64_t vkBindBufferMemory(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_WEAK void vkCmdEndRenderPass(int64_t a) { (void)a; }
SEEN_WEAK void vkDestroyBuffer(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyCommandPool(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyDescriptorPool(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyDescriptorSetLayout(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyDevice(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_WEAK void vkDestroyFence(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyFramebuffer(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyImage(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyImageView(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyInstance(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_WEAK void vkDestroyPipeline(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyPipelineLayout(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyRenderPass(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroySampler(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroySemaphore(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroyShaderModule(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroySurfaceKHR(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkDestroySwapchainKHR(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK int64_t vkDeviceWaitIdle(int64_t a) { (void)a; return 0; }
SEEN_WEAK int64_t vkEndCommandBuffer(int64_t a) { (void)a; return 0; }
SEEN_WEAK void vkFreeMemory(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void vkUnmapMemory(int64_t a, int64_t b) { (void)a; (void)b; }
#endif

// --- Vulkan wrapper stubs ---
SEEN_WEAK int64_t seen_vk_acquire_next_image(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_WEAK void seen_vk_begin_command_buffer(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_vk_begin_render_pass(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) { (void)a; (void)b; (void)c; (void)d; (void)e; }
SEEN_BOOTSTRAP_WEAK void seen_vk_begin_render_pass_depth(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_bind_compute_descriptor_set(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_bind_descriptor_set(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_bind_index_buffer(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_WEAK void seen_vk_cmd_bind_pipeline(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_bind_vertex_buffer(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_depth_image_barrier(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_dispatch_compute(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }
SEEN_WEAK void seen_vk_cmd_draw(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_draw_indexed(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_draw_indexed_indirect(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_image_barrier(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_pipeline_barrier(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_push_constants_frag(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }
SEEN_WEAK void seen_vk_cmd_reset_query_pool(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_WEAK void seen_vk_cmd_set_scissor(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) { (void)a; (void)b; (void)c; (void)d; (void)e; }
SEEN_WEAK void seen_vk_cmd_set_viewport(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) { (void)a; (void)b; (void)c; (void)d; (void)e; }
SEEN_BOOTSTRAP_WEAK void seen_vk_cmd_storage_buffer_to_indirect_barrier(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_blend_pipeline(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_compute_pipeline_with_layout(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_fullscreen_pipeline(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_graphics_pipeline(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) { (void)a; (void)b; (void)c; (void)d; (void)e; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_offscreen_framebuffer(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_offscreen_target(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_offscreen_target_nearest(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) { (void)a; (void)b; (void)c; (void)d; (void)e; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_overlay_color_pipeline(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_overlay_pipeline(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_pipeline_layout_empty(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_pipeline_layout_frag_push(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_create_storage_buffer(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_depth_pack_get_image(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_depth_pack_get_sampler(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_vk_destroy_depth_pack(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_vk_destroy_depth_resources(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_vk_destroy_framebuffers(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_vk_destroy_image_views(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_vk_destroy_offscreen_target(int64_t a) { (void)a; }
SEEN_WEAK void seen_vk_destroy_query_pool(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_vk_destroy_texture_atlas(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_command_buffer(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_framebuffer(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_last_ssbo_memory(void) { return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_query_pool_results(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_get_query_result(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_load_shader_module(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_map_memory(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_offscreen_get_image(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_offscreen_get_sampler(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_offscreen_get_view(int64_t a) { (void)a; return 0; }
SEEN_WEAK int64_t seen_vk_queue_present(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_WEAK int64_t seen_vk_queue_submit(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_vk_recreate_swapchain(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_vk_reset_fence(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_vk_wait_for_fence(int64_t a, int64_t b) { (void)a; (void)b; }

// --- SDL stubs ---
SEEN_WEAK void seen_sdl_destroy_window(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_event_key_scancode(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_event_mouse_button(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_event_mouse_dx(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_event_mouse_dy(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_event_type(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_event_window_h(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_sdl_event_window_w(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_sdl_free_event_buffer(int64_t a) { (void)a; }
SEEN_WEAK int64_t seen_sdl_poll_event(int64_t a) { (void)a; return 0; }

// --- Audio stubs ---
SEEN_BOOTSTRAP_WEAK int64_t seen_audio_init(int64_t a, int64_t b) { (void)a; (void)b; return 0; }

// --- Voxel/brick stubs ---
SEEN_BOOTSTRAP_WEAK void seen_brick_pt_clear(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_brick_pt_copy_to_gpu(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK int64_t seen_brick_pt_init(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_brick_pt_set(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_cascade2_pt_clear(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_cascade2_pt_copy_to_gpu(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK int64_t seen_cascade2_pt_init(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_cascade2_pt_set(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_cascade3_pt_clear(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_cascade3_pt_copy_to_gpu(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK int64_t seen_cascade3_pt_init(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_cascade3_pt_set(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_cascade4_pt_clear(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_cascade4_pt_copy_to_gpu(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK int64_t seen_cascade4_pt_init(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_cascade4_pt_set(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK int64_t seen_chunk_brick_file_exists(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_chunk_brick_save(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK int64_t seen_chunk_load_packed(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_chunk_save(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK int64_t seen_compute_brick_mip(int64_t a, int64_t b) { (void)a; (void)b; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_copy_sub_brick(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_group_brick_cache_create(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_group_brick_cache_invalidate(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK int64_t seen_group_brick_cache_lookup(int64_t a, int64_t b) { (void)a; (void)b; return 0; }

// --- Bootstrap-only testing / voxel classification stubs ---
SEEN_BOOTSTRAP_WEAK int64_t seen_test_pass(void) { return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_test_fail(void) { return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_voxel_behavior_is_solid(void) { return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_voxel_behavior_is_transparent(void) { return 0; }

#define SEEN_BOOTSTRAP_I64_STUB(name) SEEN_BOOTSTRAP_WEAK int64_t name(void) { return 0; }
SEEN_BOOTSTRAP_I64_STUB(seen_debug_collision_blocked)
SEEN_BOOTSTRAP_I64_STUB(seen_debug_collision_probe)
SEEN_BOOTSTRAP_I64_STUB(seen_debug_ground_column)
SEEN_BOOTSTRAP_I64_STUB(seen_debug_physics)
SEEN_BOOTSTRAP_I64_STUB(seen_debug_stepup)
SEEN_BOOTSTRAP_I64_STUB(seen_rt_atlas_clear)
SEEN_BOOTSTRAP_I64_STUB(seen_rt_atlas_upload_batch)
SEEN_BOOTSTRAP_I64_STUB(seen_shader_reload_module)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_cmd_prepare_fallback_atlas)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_create_debug_line_pipeline)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_create_host_visible_buffer)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_create_offscreen_target_sampled)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_create_offscreen_target_transfer_sampled)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_destroy_buffer)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_device_wait_idle)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_end_command_buffer)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_end_render_pass)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_free_memory)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_get_last_buffer_memory)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_get_swapchain_format)
SEEN_BOOTSTRAP_I64_STUB(seen_vk_unmap_memory)
SEEN_BOOTSTRAP_I64_STUB(seen_voxel_behavior_far_field_diag_kind)
SEEN_BOOTSTRAP_I64_STUB(seen_voxel_behavior_is_decorative_lod)
SEEN_BOOTSTRAP_I64_STUB(seen_voxel_behavior_is_landmark_ground)
SEEN_BOOTSTRAP_I64_STUB(seen_voxel_behavior_is_point_light_kind)
SEEN_BOOTSTRAP_I64_STUB(seen_voxel_behavior_is_stable_far_field)
SEEN_BOOTSTRAP_I64_STUB(seen_voxel_behavior_is_water)
SEEN_BOOTSTRAP_I64_STUB(seen_voxel_behavior_reset_defaults)
SEEN_BOOTSTRAP_I64_STUB(seen_world_to_chunk_coord)
#undef SEEN_BOOTSTRAP_I64_STUB

// --- Memory utility stubs ---
SEEN_WEAK int64_t seen_mem_alloc(int64_t a) {
    if (a <= 0 || a > INT64_MAX - (int64_t)sizeof(int64_t)) return 0;
    int64_t total = a + (int64_t)sizeof(int64_t);
    int64_t* base = (int64_t*)seen_try_calloc(1, total);
    if (!base) return 0;
    *base = total;
    return (int64_t)(base + 1);
}
SEEN_WEAK void seen_mem_free(int64_t a) {
    if (!a) return;
    int64_t* base = ((int64_t*)a) - 1;
    seen_runtime_free_budgeted(base, *base);
}
SEEN_WEAK void seen_memcpy_bytes(int64_t dst, int64_t src, int64_t n) { if (dst && src && n > 0) memcpy((void*)dst, (void*)src, (size_t)n); }
SEEN_WEAK void seen_memcpy_floats(int64_t dst, int64_t src, int64_t n) { if (dst && src && n > 0) memcpy((void*)dst, (void*)src, (size_t)n * sizeof(float)); }
SEEN_WEAK void seen_memcpy_ints(int64_t dst, int64_t src, int64_t n) { if (dst && src && n > 0) memcpy((void*)dst, (void*)src, (size_t)n * sizeof(int64_t)); }
SEEN_WEAK int64_t seen_mem_load_i32(int64_t ptr, int64_t off) { return ptr ? (int64_t)(*(int32_t*)((char*)ptr + off)) : 0; }
SEEN_WEAK void seen_mem_store_f32(int64_t ptr, int64_t off, double val) { if (ptr) *(float*)((char*)ptr + off) = (float)val; }
SEEN_WEAK void seen_mem_store_i32(int64_t ptr, int64_t off, int64_t val) { if (ptr) *(int32_t*)((char*)ptr + off) = (int32_t)val; }

// --- Performance/debug stubs ---
SEEN_BOOTSTRAP_WEAK void seen_perf_10b_metrics(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_perf_cascade_metrics(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_perf_log(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_perf_log_gpu(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_perf_log_update_phases(int64_t a, int64_t b, int64_t c, int64_t d) { (void)a; (void)b; (void)c; (void)d; }
SEEN_BOOTSTRAP_WEAK void seen_perf_memory(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_perf_scale_metrics(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_perf_stats(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_perf_warn(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_debug_log_load(int64_t a, int64_t b) { (void)a; (void)b; }
SEEN_BOOTSTRAP_WEAK void seen_debug_mesh(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }
SEEN_BOOTSTRAP_WEAK void seen_debug_print_int(int64_t a) { (void)a; }
SEEN_BOOTSTRAP_WEAK void seen_debug_spawn(int64_t a, int64_t b, int64_t c) { (void)a; (void)b; (void)c; }

// --- GPU request stubs ---
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_req_get_gx(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_req_get_gy(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_req_get_gz(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_req_get_kind(int64_t a) { (void)a; return 0; }

// --- GPU runtime link fallbacks ---
// Strong definitions from seen_gpu.c override these when the GPU runtime object is linked.
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_init(void) { return 0; }
SEEN_BOOTSTRAP_WEAK void seen_gpu_shutdown(void) {}
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_is_available(void) { return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_device_type(void) { return -1; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_create(int64_t size, int64_t usage) { (void)size; (void)usage; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_write(int64_t handle, void* data, int64_t size) { (void)handle; (void)data; (void)size; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_read(int64_t handle, void* data, int64_t size) { (void)handle; (void)data; (void)size; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_write_float_array(int64_t handle, void* array_ptr, int64_t count) { (void)handle; (void)array_ptr; (void)count; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_read_float_array(int64_t handle, void* array_ptr, int64_t count) { (void)handle; (void)array_ptr; (void)count; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_write_int_array(int64_t handle, void* array_ptr, int64_t count) { (void)handle; (void)array_ptr; (void)count; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_read_int_array(int64_t handle, void* array_ptr, int64_t count) { (void)handle; (void)array_ptr; (void)count; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_write_f32_scalar(int64_t handle, double value) { (void)handle; (void)value; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_buffer_write_i32_scalar(int64_t handle, int64_t value) { (void)handle; (void)value; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_gpu_buffer_destroy(int64_t handle) { (void)handle; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_shader_load(SeenString spirv_path) { (void)spirv_path; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_pipeline_create(int64_t shader_handle, int64_t binding_count) { (void)shader_handle; (void)binding_count; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_gpu_pipeline_destroy(int64_t handle) { (void)handle; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_dispatch(int64_t pipeline_handle, int64_t gx, int64_t gy, int64_t gz, int64_t* buffers, int64_t buffer_count) { (void)pipeline_handle; (void)gx; (void)gy; (void)gz; (void)buffers; (void)buffer_count; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_dispatch_handles(int64_t pipeline_handle, int64_t gx, int64_t gy, int64_t gz, int64_t h0, int64_t h1, int64_t h2, int64_t h3, int64_t h4, int64_t h5, int64_t h6, int64_t h7, int64_t buffer_count) { (void)pipeline_handle; (void)gx; (void)gy; (void)gz; (void)h0; (void)h1; (void)h2; (void)h3; (void)h4; (void)h5; (void)h6; (void)h7; (void)buffer_count; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_dispatch_indirect(int64_t pipeline_handle, int64_t indirect_buf_handle, int64_t* buffers, int64_t buffer_count) { (void)pipeline_handle; (void)indirect_buf_handle; (void)buffers; (void)buffer_count; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_fence_create(void) { return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_fence_wait(int64_t handle, int64_t timeout_ns) { (void)handle; (void)timeout_ns; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_gpu_fence_destroy(int64_t handle) { (void)handle; }
SEEN_BOOTSTRAP_WEAK int64_t seen_gpu_device_wait_idle(void) { return 0; }
SEEN_BOOTSTRAP_WEAK void seen_barrier(void) {}

// --- Packed chunk extra stubs ---
SEEN_BOOTSTRAP_WEAK int64_t seen_packed_chunk_data_ptr(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK int64_t seen_packed_chunk_is_empty(int64_t a) { (void)a; return 1; }
SEEN_BOOTSTRAP_WEAK int64_t seen_rle_total_memory(void) { return 0; }

// --- Shader hot-reload stubs ---
SEEN_BOOTSTRAP_WEAK int64_t seen_shader_check_modified(int64_t a) { (void)a; return 0; }
SEEN_BOOTSTRAP_WEAK void seen_shader_register_watch(int64_t a, int64_t b) { (void)a; (void)b; }

/* Irreducible official SPIRV-Tools C ABI. Seen owns input limits, artifact and
   device policy; this adapter only loads/calls/destroys the vendor validator.
   No SDK is located or loaded unless validation is explicitly requested. */
int32_t seen_spirv_validate_binary(SeenString binary, int32_t vulkan_version) {
    if (!seen_str_ptr(&binary) || ((uintptr_t)seen_str_ptr(&binary) & 3U) ||
        seen_str_len(binary) < 20 || seen_str_len(binary) > 33554432 || (seen_str_len(binary) % 4) != 0)
        return -4; /* SPV_ERROR_INVALID_BINARY */
#if defined(__linux__)
    const uint32_t *words = (const uint32_t *)seen_str_ptr(&binary);
    size_t count = (size_t)seen_str_len(binary) / sizeof(uint32_t);
    if (vulkan_version != 12 && vulkan_version != 13) return -4;
    void *library = dlopen("libSPIRV-Tools-shared.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) return -1000;
    typedef _Bool (*ParseEnv)(const char *, int *);
    typedef void *(*CreateContext)(int);
    typedef void (*DestroyContext)(void *);
    typedef int32_t (*ValidateBinary)(const void *, const uint32_t *, size_t, void **);
    typedef void (*DestroyDiagnostic)(void *);
    ParseEnv parse_env = (ParseEnv)dlsym(library, "spvParseTargetEnv");
    CreateContext create = (CreateContext)dlsym(library, "spvContextCreate");
    DestroyContext destroy = (DestroyContext)dlsym(library, "spvContextDestroy");
    ValidateBinary validate = (ValidateBinary)dlsym(library, "spvValidateBinary");
    DestroyDiagnostic destroy_diagnostic = (DestroyDiagnostic)dlsym(library, "spvDiagnosticDestroy");
    if (!parse_env || !create || !destroy || !validate || !destroy_diagnostic) {
        dlclose(library);
        return -1000;
    }
    int environment = 0;
    if (!parse_env(vulkan_version == 12 ? "vulkan1.2" : "vulkan1.3", &environment)) {
        dlclose(library);
        return -1000;
    }
    void *context = create(environment);
    if (!context) {
        dlclose(library);
        return -2; /* SPV_ERROR_OUT_OF_MEMORY */
    }
    void *diagnostic = NULL;
    int32_t status = validate(context, words, (size_t)count, &diagnostic);
    destroy_diagnostic(diagnostic);
    destroy(context);
    dlclose(library);
    return status;
#else
    (void)vulkan_version;
    return -1000;
#endif
}

// The actual main function should be defined in user code as seen_main
// This wrapper initializes the runtime
#ifdef SEEN_RUNTIME_MAIN
extern int seen_main(void);

int main(int argc, char** argv) {
    seen_runtime_init(argc, argv);
    if (seen_deterministic_runtime_status() < 0) {
        fprintf(stderr,
            "error: core.004e.invalid: deterministic runtime inputs are invalid or exceed their bounds\n");
        return 70;
    }
    return seen_main();
}
#endif

/* Automatic drop (FEL-3118) of the runtime-native collections: call the
 * element type's drop glue for every stored 8-byte element. The container
 * is then released by its Vec_free* / BTreeMap_free* / LinkedList_free*
 * destroy function (which never frees the elements themselves). */
void seen_vec_drop_values(void* vecPtr, void (*drop_value)(int64_t)) {
    SeenVec* vec = (SeenVec*)vecPtr;
    if (!vec || !drop_value || !vec->data) return;
    for (int64_t i = 0; i < vec->length; i++) drop_value(vec->data[i]);
}

void seen_btreemap_drop_values(void* mapPtr, int64_t entry_size,
    int64_t value_offset, void (*drop_value)(int64_t)) {
    SeenBTreeMap* map = (SeenBTreeMap*)mapPtr;
    if (!map || !drop_value || !map->entries) return;
    if (entry_size <= 0 || value_offset < 0 || value_offset + 8 > entry_size) {
        fputs("seen_btreemap_drop_values: invalid entry geometry\n", stderr);
        abort();
    }
    char* entries = (char*)map->entries;
    for (int64_t i = 0; i < map->length; i++) {
        int64_t* slot = (int64_t*)(entries + i * entry_size + value_offset);
        int64_t value = *slot;
        *slot = 0;
        if (value) drop_value(value);
    }
}

void seen_linkedlist_drop_values(void* llPtr, void (*drop_value)(int64_t)) {
    SeenLinkedList* ll = (SeenLinkedList*)llPtr;
    if (!ll || !drop_value) return;
    for (LLNode* cur = ll->head; cur; cur = cur->next) drop_value(cur->value);
}

// Keep allocation notification macros private to this translation unit.
#undef free
#ifdef _WIN32
#undef seen_aligned_free
#define seen_aligned_free _aligned_free
#endif
