// Seen Region Runtime Implementation
// Provides region-based memory allocation for @preallocate decorator
// Supports CXL-aware NUMA-affinity allocation via mbind()

#ifdef __linux__
#define _GNU_SOURCE
#endif
#include "seen_region.h"
#include "seen_runtime.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/mman.h>
#include <pthread.h>

#ifdef __linux__
#include <unistd.h>
#include <linux/mempolicy.h>
#include <sys/syscall.h>

// Wrapper for mbind syscall (avoids libnuma dependency)
static long seen_mbind(void *addr, unsigned long len, int mode,
                       const unsigned long *nodemask, unsigned long maxnode,
                       unsigned flags) {
    return syscall(SYS_mbind, addr, len, mode, nodemask, maxnode, flags);
}

static int seen_numa_node_count(void) {
    // Count NUMA nodes via /sys
    int count = 0;
    char path[128];
    for (int i = 0; i < 16; i++) {
        snprintf(path, sizeof(path), "/sys/devices/system/node/node%d", i);
        if (access(path, F_OK) == 0) {
            count++;
        } else {
            break;
        }
    }
    return count;
}
#endif

// ============================================================================
// Configuration
// ============================================================================

#define SEEN_MAX_REGIONS 256
#define SEEN_MAX_REGION_STACK 64
#define SEEN_MAX_HANDLES 65536
#define SEEN_DEFAULT_ALIGNMENT 16
#define SEEN_GLOBAL_REGION_SIZE (64 * 1024 * 1024)  // 64MB default global region

// ============================================================================
// Global State
// ============================================================================

// Threading model.
//   - The region registry, the region id counter and the generational handle
//     table are process-wide and guarded by g_region_lock (recursive, because
//     destroying a region destroys its children).
//   - The region stack (push/pop/current) is per thread.
//   - A region's bump pointer is not synchronised: one thread allocates from a
//     region at a time. The global default region is the exception; it is
//     shared by every thread and its allocations take g_region_lock.
static pthread_mutex_t g_region_lock;
static pthread_once_t g_region_lock_once = PTHREAD_ONCE_INIT;

static void seen_region_lock_init(void) {
    pthread_mutexattr_t attributes;
    if (pthread_mutexattr_init(&attributes) != 0 ||
        pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE) != 0 ||
        pthread_mutex_init(&g_region_lock, &attributes) != 0) {
        fputs("Seen runtime error: cannot create the region lock\n", stderr);
        abort();
    }
    pthread_mutexattr_destroy(&attributes);
}

static void seen_region_lock(void) {
    pthread_once(&g_region_lock_once, seen_region_lock_init);
    pthread_mutex_lock(&g_region_lock);
}

static void seen_region_unlock(void) {
    pthread_mutex_unlock(&g_region_lock);
}

// Active regions
static SeenRegion* g_regions[SEEN_MAX_REGIONS];
static int g_region_count = 0;
static int64_t g_next_region_id = 1;

// Region stack for nested allocations (per thread)
static _Thread_local SeenRegion* g_region_stack[SEEN_MAX_REGION_STACK];
static _Thread_local int g_region_stack_depth = 0;

// Global default region
static SeenRegion* g_global_region = NULL;

// Generational handle table.
//
// A slot's generation only grows: +1 when a handle is issued (odd while
// live), +1 when the handle is invalidated (even while free). A slot whose
// generation reaches SEEN_HANDLE_GENERATION_RETIRED is retired: it is never
// issued again. Generations therefore always fit in the 16 bits of the
// packed int64 handle and are never reused, so a stale handle can never
// match a later allocation.
#define SEEN_HANDLE_GENERATION_RETIRED 0xFFFE

typedef struct {
    void* ptr;              // Pointer to allocated memory
    int64_t generation;     // Generation counter
    int64_t region_id;      // Region this belongs to
    int active;             // Is this slot active?
} HandleSlot;

static HandleSlot g_handle_table[SEEN_MAX_HANDLES];
// Slots [0, g_handle_fresh) have been issued at least once; reusable ones
// are stacked in g_handle_free.
static int32_t g_handle_free[SEEN_MAX_HANDLES];
static int32_t g_handle_free_count = 0;
static int32_t g_handle_fresh = 0;
static int64_t g_handle_retired = 0;

// Initialization flag
static int g_region_initialized = 0;

// Invalidate every live handle of a region. Caller holds g_region_lock.
static void seen_region_invalidate_handles(SeenRegion* region) {
    if (region->handle_count <= 0) return;
    for (int32_t i = 0; i < g_handle_fresh; i++) {
        HandleSlot* slot = &g_handle_table[i];
        if (!slot->active || slot->region_id != region->region_id) continue;
        slot->active = 0;
        slot->generation++;
        slot->ptr = NULL;
        if (slot->generation >= SEEN_HANDLE_GENERATION_RETIRED) {
            g_handle_retired++;
        } else {
            g_handle_free[g_handle_free_count++] = i;
        }
    }
    region->handle_count = 0;
}

__attribute__((noreturn, cold))
static void seen_region_panic_stale(SeenRegionHandle handle, const char* reason) {
    fprintf(stderr,
        "PANIC: region.stale: %s (slot %lld, handle generation %lld, region #%lld)\n",
        reason, (long long)handle.slot_index, (long long)handle.generation,
        (long long)handle.region_id);
    fflush(stderr);
    abort();
}

// ============================================================================
// Initialization
// ============================================================================

void __seen_region_init(void) {
    seen_region_lock();
    if (!g_region_initialized) {
        // The handle table is zero-initialised static storage. The global
        // default region is created on first use (seen_region_global_lazy):
        // a program that only makes its own regions never reserves it.
        g_region_initialized = 1;
    }
    seen_region_unlock();
}

static SeenRegion* seen_region_global_lazy(void) {
    SeenRegion* existing = __atomic_load_n(&g_global_region, __ATOMIC_ACQUIRE);
    if (existing) return existing;
    __seen_region_init();
    seen_region_lock();
    if (!g_global_region) {
        SeenRegion* created = __seen_region_create_named(
            SEEN_GLOBAL_REGION_SIZE,
            SEEN_REGION_BUMP,
            "global"
        );
        __atomic_store_n(&g_global_region, created, __ATOMIC_RELEASE);
    }
    SeenRegion* region = g_global_region;
    seen_region_unlock();
    return region;
}

// ============================================================================
// Region Creation/Destruction
// ============================================================================

SeenRegion* __seen_region_create(int64_t size, int32_t strategy) {
    return __seen_region_create_named(size, strategy, NULL);
}

SeenRegion* __seen_region_create_named(int64_t size, int32_t strategy, const char* name) {
    __seen_region_init();

    if (g_region_count >= SEEN_MAX_REGIONS) {
        fprintf(stderr, "ERROR: Maximum number of regions reached (%d)\n", SEEN_MAX_REGIONS);
        return NULL;
    }

    if (size <= 0) {
        fprintf(stderr, "ERROR: Invalid region size: %ld\n", (long)size);
        return NULL;
    }

    // Allocate region structure
    SeenRegion* region = (SeenRegion*)seen_try_malloc(sizeof(SeenRegion));
    if (!region) {
        fprintf(stderr, "ERROR: Failed to allocate region structure\n");
        return NULL;
    }

    // Allocate region memory (strategy-dependent)
    void* base = NULL;

    if (strategy == SEEN_REGION_GPU) {
        // GPU-visible memory: page-aligned mmap suitable for Vulkan vkMapMemory
        if (!seen_memory_try_reserve_bytes(size)) {
            seen_memory_release_bytes((int64_t)sizeof(SeenRegion));
            free(region);
            return NULL;
        }
        base = mmap(NULL, (size_t)size,
                    PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) {
            fprintf(stderr, "ERROR: mmap failed for GPU region (%ld bytes)\n", (long)size);
            seen_memory_release_bytes(size);
            seen_memory_release_bytes((int64_t)sizeof(SeenRegion));
            free(region);
            return NULL;
        }
    } else if (strategy == SEEN_REGION_CXL_NEAR || strategy == SEEN_REGION_CXL_FAR) {
        // Use mmap for CXL/NUMA-aware allocation
        if (!seen_memory_try_reserve_bytes(size)) {
            seen_memory_release_bytes((int64_t)sizeof(SeenRegion));
            free(region);
            return NULL;
        }
        base = mmap(NULL, (size_t)size,
                    PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) {
            fprintf(stderr, "ERROR: mmap failed for CXL region (%ld bytes)\n", (long)size);
            seen_memory_release_bytes(size);
            seen_memory_release_bytes((int64_t)sizeof(SeenRegion));
            free(region);
            return NULL;
        }
#ifdef __linux__
        int numa_nodes = seen_numa_node_count();
        if (numa_nodes > 1) {
            if (strategy == SEEN_REGION_CXL_NEAR) {
                // Bind to local NUMA node (node 0)
                unsigned long nodemask = 1UL;
                seen_mbind(base, (size_t)size, MPOL_BIND, &nodemask, 8, 0);
            } else {
                // Bind to remote/CXL NUMA node (node 1+)
                unsigned long nodemask = 2UL;
                seen_mbind(base, (size_t)size, MPOL_BIND, &nodemask, 8, 0);
                // Falls back to default allocation if mbind fails
            }
        }
#endif
    } else {
        base = seen_try_malloc(size);
    }

    if (!base) {
        fprintf(stderr, "ERROR: Failed to allocate region memory (%ld bytes)\n", (long)size);
        seen_memory_release_bytes((int64_t)sizeof(SeenRegion));
        free(region);
        return NULL;
    }

    // Initialize region
    seen_region_lock();
    if (g_region_count >= SEEN_MAX_REGIONS) {
        seen_region_unlock();
        fprintf(stderr, "ERROR: Maximum number of regions reached (%d)\n", SEEN_MAX_REGIONS);
        if (strategy == SEEN_REGION_GPU || strategy == SEEN_REGION_CXL_NEAR ||
            strategy == SEEN_REGION_CXL_FAR) {
            munmap(base, (size_t)size);
        } else {
            free(base);
        }
        seen_memory_release_bytes(size);
        seen_memory_release_bytes((int64_t)sizeof(SeenRegion));
        free(region);
        return NULL;
    }
    region->base = base;
    region->size = (size_t)size;
    region->offset = 0;
    region->peak_usage = 0;
    region->alloc_count = 0;
    region->budget = 0;
    region->region_id = g_next_region_id++;
    region->parent_id = (g_region_stack_depth > 0)
        ? g_region_stack[g_region_stack_depth - 1]->region_id
        : -1;
    region->strategy = (SeenRegionStrategy)strategy;
    region->active = 1;
    region->name = name;
    region->pinning_attrs = NULL;  // VSD pinning attributes (optional)
    region->handle_count = 0;

    // Register region
    g_regions[g_region_count++] = region;
    seen_region_unlock();

    return region;
}

void __seen_region_destroy(SeenRegion* region) {
    if (!region) return;
    seen_region_lock();

    // Cascading destroy: destroy child regions first
    for (int i = g_region_count - 1; i >= 0; i--) {
        if (g_regions[i] && g_regions[i]->parent_id == region->region_id) {
            __seen_region_destroy(g_regions[i]);
            i = g_region_count;  // restart scan since array shifted
        }
    }

    // Invalidate all handles for this region
    seen_region_invalidate_handles(region);

    // Free pinning attributes if present
    if (region->pinning_attrs) {
        seen_memory_release_bytes((int64_t)sizeof(*region->pinning_attrs));
        free(region->pinning_attrs);
        region->pinning_attrs = NULL;
    }

    // Free memory (strategy-dependent)
    if (region->base) {
        if (region->strategy == SEEN_REGION_GPU ||
            region->strategy == SEEN_REGION_CXL_NEAR ||
            region->strategy == SEEN_REGION_CXL_FAR) {
            seen_memory_release_bytes((int64_t)region->size);
            munmap(region->base, region->size);
        } else {
            seen_memory_release_bytes((int64_t)region->size);
            free(region->base);
        }
        region->base = NULL;
    }

    region->active = 0;
    region->size = 0;
    region->offset = 0;

    // Remove from regions list
    for (int i = 0; i < g_region_count; i++) {
        if (g_regions[i] == region) {
            // Shift remaining regions
            for (int j = i; j < g_region_count - 1; j++) {
                g_regions[j] = g_regions[j + 1];
            }
            g_region_count--;
            break;
        }
    }

    // Free region structure
    seen_memory_release_bytes((int64_t)sizeof(SeenRegion));
    free(region);
    seen_region_unlock();
}

void __seen_region_reset(SeenRegion* region) {
    if (!region) return;

    // Reset offset but keep memory
    region->offset = 0;
    region->alloc_count = 0;

    // Invalidate handles but don't free
    seen_region_lock();
    seen_region_invalidate_handles(region);
    seen_region_unlock();
}

// ============================================================================
// Region Allocation
// ============================================================================

static void* seen_region_alloc_unlocked(SeenRegion* region, int64_t size, int64_t alignment);

void* __seen_region_alloc(SeenRegion* region, int64_t size, int64_t alignment) {
    if (!region) return NULL;
    if (region != __atomic_load_n(&g_global_region, __ATOMIC_ACQUIRE)) {
        return seen_region_alloc_unlocked(region, size, alignment);
    }
    // The global default region is shared by every thread. Its capacity
    // never changes, so an oversized request is refused without the lock.
    if (size <= 0 || (uint64_t)size > (uint64_t)SEEN_GLOBAL_REGION_SIZE) return NULL;
    seen_region_lock();
    void* ptr = seen_region_alloc_unlocked(region, size, alignment);
    seen_region_unlock();
    return ptr;
}

static void* seen_region_alloc_unlocked(SeenRegion* region, int64_t size, int64_t alignment) {
    if (!region || !region->active || !region->base) {
        return NULL;
    }

    if (size <= 0) {
        return NULL;
    }

    // Use default alignment if not specified
    if (alignment <= 0) {
        alignment = SEEN_DEFAULT_ALIGNMENT;
    }

    // Align current offset
    size_t aligned_offset = (region->offset + alignment - 1) & ~(alignment - 1);

    // Check budget
    if (region->budget > 0 && aligned_offset + (size_t)size > region->budget) {
        fprintf(stderr, "ERROR: Region #%ld budget exceeded (%zu / %zu bytes)\n",
                (long)region->region_id, aligned_offset + (size_t)size, region->budget);
        return NULL;
    }

    // Check if there's enough space
    if (aligned_offset + (size_t)size > region->size) {
        // Region is full
        return NULL;
    }

    // Get pointer to allocated memory
    void* ptr = (char*)region->base + aligned_offset;

    // Update offset
    region->offset = aligned_offset + (size_t)size;

    // Update peak usage
    if (region->offset > region->peak_usage) {
        region->peak_usage = region->offset;
    }

    // Update allocation count
    region->alloc_count++;

    // Zero-initialize memory (like calloc)
    memset(ptr, 0, (size_t)size);

    return ptr;
}

int64_t __seen_region_remaining(SeenRegion* region) {
    if (!region || !region->active) return 0;
    return (int64_t)(region->size - region->offset);
}

int64_t __seen_region_used(SeenRegion* region) {
    if (!region || !region->active) return 0;
    return (int64_t)region->offset;
}

int64_t __seen_region_peak(SeenRegion* region) {
    if (!region || !region->active) return 0;
    return (int64_t)region->peak_usage;
}

int64_t __seen_region_alloc_count(SeenRegion* region) {
    if (!region || !region->active) return 0;
    return (int64_t)region->alloc_count;
}

void __seen_region_set_budget(SeenRegion* region, int64_t budget_bytes) {
    if (!region) return;
    region->budget = (budget_bytes > 0) ? (size_t)budget_bytes : 0;
}

// ============================================================================
// Region Stack
// ============================================================================

void __seen_region_push(SeenRegion* region) {
    if (!region) return;

    if (g_region_stack_depth >= SEEN_MAX_REGION_STACK) {
        fprintf(stderr, "ERROR: Region stack overflow (max depth %d)\n", SEEN_MAX_REGION_STACK);
        return;
    }

    g_region_stack[g_region_stack_depth++] = region;
}

SeenRegion* __seen_region_pop(void) {
    if (g_region_stack_depth <= 0) {
        return NULL;
    }

    return g_region_stack[--g_region_stack_depth];
}

SeenRegion* __seen_region_current(void) {
    if (g_region_stack_depth <= 0) {
        return seen_region_global_lazy();
    }

    return g_region_stack[g_region_stack_depth - 1];
}

SeenRegion* __seen_region_global(void) {
    return seen_region_global_lazy();
}

// ============================================================================
// Generational Handles
// ============================================================================

SeenRegionHandle __seen_region_alloc_handle(SeenRegion* region, int64_t size) {
    SeenRegionHandle handle = {0, 0, -1};

    if (!region || !region->active) {
        return handle;
    }

    // Allocate memory
    void* ptr = __seen_region_alloc(region, size, SEEN_DEFAULT_ALIGNMENT);
    if (!ptr) {
        return handle;
    }

    // Take a reusable slot, else a never-used one. A full table is an
    // allocation failure: a live slot is never taken from another handle.
    seen_region_lock();
    int32_t slot = -1;
    if (g_handle_free_count > 0) {
        slot = g_handle_free[--g_handle_free_count];
    } else if (g_handle_fresh < SEEN_MAX_HANDLES) {
        slot = g_handle_fresh++;
    }
    if (slot < 0) {
        seen_region_unlock();
        return handle;
    }

    // Set up handle slot
    g_handle_table[slot].ptr = ptr;
    g_handle_table[slot].generation++;
    g_handle_table[slot].region_id = region->region_id;
    g_handle_table[slot].active = 1;
    region->handle_count++;

    // Create handle
    handle.region_id = region->region_id;
    handle.generation = g_handle_table[slot].generation;
    handle.slot_index = slot;
    seen_region_unlock();

    return handle;
}

// Shared lookup. Returns NULL and sets *reason when the handle is not valid.
static void* seen_region_handle_lookup(SeenRegionHandle handle, const char** reason) {
    if (handle.slot_index < 0 || handle.slot_index >= SEEN_MAX_HANDLES) {
        *reason = "invalid region handle";
        return NULL;
    }

    seen_region_lock();
    HandleSlot* slot = &g_handle_table[handle.slot_index];
    void* ptr = NULL;
    if (!slot->active || slot->generation != handle.generation) {
        *reason = "region handle used after its region was destroyed or reset";
    } else if (slot->region_id != handle.region_id) {
        *reason = "region handle does not belong to its region";
    } else {
        ptr = slot->ptr;
        *reason = NULL;
    }
    seen_region_unlock();
    return ptr;
}

void* __seen_region_deref_handle(SeenRegionHandle handle) {
    const char* reason = NULL;
    void* ptr = seen_region_handle_lookup(handle, &reason);
    if (__builtin_expect(reason != NULL, 0)) seen_region_panic_stale(handle, reason);
    return ptr;
}

void* __seen_region_try_deref_handle(SeenRegionHandle handle) {
    const char* reason = NULL;
    return seen_region_handle_lookup(handle, &reason);
}

int __seen_region_handle_valid(SeenRegionHandle handle) {
    const char* reason = NULL;
    (void)seen_region_handle_lookup(handle, &reason);
    return reason == NULL ? 1 : 0;
}

// ============================================================================
// Debug/Profiling
// ============================================================================

void __seen_region_print_stats(SeenRegion* region) {
    if (!region) {
        fprintf(stderr, "Region: (null)\n");
        return;
    }

    fprintf(stderr, "Region #%ld%s%s%s:\n",
            (long)region->region_id,
            region->name ? " (" : "",
            region->name ? region->name : "",
            region->name ? ")" : "");
    fprintf(stderr, "  Active: %s\n", region->active ? "yes" : "no");
    fprintf(stderr, "  Strategy: %d\n", region->strategy);
    fprintf(stderr, "  Size: %zu bytes (%.2f MB)\n",
            region->size, (double)region->size / (1024 * 1024));
    fprintf(stderr, "  Used: %zu bytes (%.1f%%)\n",
            region->offset,
            region->size > 0 ? (100.0 * region->offset / region->size) : 0);
    fprintf(stderr, "  Peak: %zu bytes (%.1f%%)\n",
            region->peak_usage,
            region->size > 0 ? (100.0 * region->peak_usage / region->size) : 0);
    fprintf(stderr, "  Allocations: %zu\n", region->alloc_count);
    fprintf(stderr, "  Budget: %s\n",
            region->budget > 0 ? "set" : "none");
    if (region->budget > 0) {
        fprintf(stderr, "  Budget limit: %zu bytes (%.2f MB)\n",
                region->budget, (double)region->budget / (1024 * 1024));
    }
    fprintf(stderr, "  Remaining: %zu bytes\n", region->size - region->offset);
}

void __seen_region_print_all(void) {
    seen_region_lock();
    fprintf(stderr, "\n=== SEEN REGION STATUS ===\n");
    fprintf(stderr, "Active regions: %d\n", g_region_count);
    fprintf(stderr, "Stack depth: %d\n", g_region_stack_depth);
    fprintf(stderr, "\n");

    for (int i = 0; i < g_region_count; i++) {
        __seen_region_print_stats(g_regions[i]);
        fprintf(stderr, "\n");
    }

    // Count active handles
    int active_handles = 0;
    for (int i = 0; i < g_handle_fresh; i++) {
        if (g_handle_table[i].active) {
            active_handles++;
        }
    }
    fprintf(stderr, "Active handles: %d / %d (retired slots: %lld)\n",
            active_handles, SEEN_MAX_HANDLES, (long long)g_handle_retired);
    fprintf(stderr, "===========================\n");
    seen_region_unlock();
}

// Print all region stats (public API for seen_perf_report)
void seen_perf_report(void) {
    __seen_region_print_all();
}

// ============================================================================
// Seen-Friendly Wrappers (all int64_t for Seen type system compatibility)
// These bridge from Seen's Int (i64) to the internal ptr-based API
// ============================================================================

int64_t seen_region_create(int64_t size, int64_t strategy) {
    return (int64_t)(uintptr_t)__seen_region_create(size, (int32_t)strategy);
}

int64_t seen_region_alloc(int64_t region_handle, int64_t size, int64_t alignment) {
    return (int64_t)(uintptr_t)__seen_region_alloc(
        (SeenRegion*)(uintptr_t)region_handle, size, alignment);
}

void seen_region_destroy(int64_t region_handle) {
    __seen_region_destroy((SeenRegion*)(uintptr_t)region_handle);
}

void seen_region_reset(int64_t region_handle) {
    __seen_region_reset((SeenRegion*)(uintptr_t)region_handle);
}

int64_t seen_region_used(int64_t region_handle) {
    return __seen_region_used((SeenRegion*)(uintptr_t)region_handle);
}

int64_t seen_region_remaining(int64_t region_handle) {
    return __seen_region_remaining((SeenRegion*)(uintptr_t)region_handle);
}

int64_t seen_region_peak(int64_t region_handle) {
    return __seen_region_peak((SeenRegion*)(uintptr_t)region_handle);
}

void seen_region_push(int64_t region_handle) {
    __seen_region_push((SeenRegion*)(uintptr_t)region_handle);
}

int64_t seen_region_pop(void) {
    return (int64_t)(uintptr_t)__seen_region_pop();
}

int64_t seen_region_current(void) {
    return (int64_t)(uintptr_t)__seen_region_current();
}

int64_t seen_region_alloc_handle(int64_t region_handle, int64_t size) {
    SeenRegion* region = (SeenRegion*)(uintptr_t)region_handle;
    SeenRegionHandle h = {0, 0, -1};
    // A region id that does not fit the packed form gets the invalid handle
    // rather than a truncated id that could name another region.
    if (region && region->region_id <= 0xFFFFFFFFLL) {
        h = __seen_region_alloc_handle(region, size);
    }
    // Pack 3 fields into single int64:
    //   bits  0-15: slot_index (max 65535; 0xFFFF with generation 0 is the
    //               invalid handle)
    //   bits 16-31: generation (always < 0xFFFE: slots retire before the
    //               generation can exceed 16 bits, so nothing is truncated)
    //   bits 32-63: region_id (checked above)
    return (int64_t)(((uint64_t)h.region_id & 0xFFFFFFFF) << 32)
         | ((h.generation & 0xFFFF) << 16)
         | (h.slot_index & 0xFFFF);
}

static SeenRegionHandle unpack_handle(int64_t packed) {
    SeenRegionHandle h;
    h.slot_index = packed & 0xFFFF;
    h.generation = (packed >> 16) & 0xFFFF;
    h.region_id = (packed >> 32) & 0xFFFFFFFF;
    return h;
}

int64_t seen_region_deref_handle(int64_t packed_handle) {
    SeenRegionHandle h = unpack_handle(packed_handle);
    void* ptr = __seen_region_deref_handle(h);
    return (int64_t)(uintptr_t)ptr;
}

int64_t seen_region_try_deref_handle(int64_t packed_handle) {
    SeenRegionHandle h = unpack_handle(packed_handle);
    void* ptr = __seen_region_try_deref_handle(h);
    return (int64_t)(uintptr_t)ptr;
}

int64_t seen_region_handle_valid(int64_t packed_handle) {
    SeenRegionHandle h = unpack_handle(packed_handle);
    return __seen_region_handle_valid(h);
}

// ============================================================================
// GPU Region Operations
// ============================================================================

void __seen_region_gpu_sync(SeenRegion* region) {
    if (!region || !region->active) return;
    if (region->strategy != SEEN_REGION_GPU) return;
    // Stub: in a real implementation, this would call vkFlushMappedMemoryRanges
    // or equivalent GPU memory synchronization
    __sync_synchronize();
}

void __seen_region_gpu_map(SeenRegion* region) {
    if (!region || !region->active) return;
    if (region->strategy != SEEN_REGION_GPU) return;
    // Stub: GPU memory is already mapped via mmap; future Vulkan integration
    // would call vkMapMemory here
}

void __seen_region_gpu_unmap(SeenRegion* region) {
    if (!region || !region->active) return;
    if (region->strategy != SEEN_REGION_GPU) return;
    // Stub: future Vulkan integration would call vkUnmapMemory here
}
