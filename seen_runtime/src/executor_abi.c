#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "executor_abi.h"
#include "../sync_abi.h"
#include <stdlib.h>

#if ((defined(__linux__) && defined(__x86_64__)) || \
     (defined(__APPLE__) && (defined(__x86_64__) || defined(__aarch64__)))) && \
    !defined(SEEN_EXECUTOR_FORCE_UNSUPPORTED)
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <unistd.h>
#if defined(__linux__)
#include <sched.h>
#include <sys/syscall.h>
#include <linux/mempolicy.h>
#endif

/* Static storage prevents allocation failure from losing a joinable thread.
 * Slots stay occupied until a successful join, including after thread exit. */
#ifndef SEEN_EXECUTOR_THREAD_SLOTS
#define SEEN_EXECUTOR_THREAD_SLOTS 256U
#endif
#define SEEN_EXECUTOR_MIN_STACK UINT64_C(65536)
#define SEEN_EXECUTOR_MAX_STACK UINT64_C(8388608)

typedef struct SeenExecutorThreadSlot {
    pthread_t thread;
    SeenExecutorEntry entry;
    int64_t argument;
    uint64_t core_lease;
    uint32_t generation;
    int occupied;
    int joining;
    /* A leased worker has bound its own core lease (start handshake). */
    int bound;
} SeenExecutorThreadSlot;

static SeenExecutorThreadSlot seen_executor_threads[SEEN_EXECUTOR_THREAD_SLOTS];
static pthread_mutex_t seen_executor_registry = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t seen_executor_thread_count;
static _Thread_local uint64_t seen_executor_owner;
static _Thread_local int64_t seen_executor_task;
static _Thread_local uint64_t seen_executor_worker_core;
/* Creation returns only after a leased worker bound its lease, so the live
 * lease and allocation counts are settled when the executor is handed out. */
static pthread_mutex_t seen_executor_start_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t seen_executor_start_signal = PTHREAD_COND_INITIALIZER;
static _Thread_local SeenExecutorThreadSlot *seen_executor_current_slot;

static void seen_executor_await_started(const uint64_t *handle) {
    SeenExecutorThreadSlot *slot = &seen_executor_threads[(uint32_t)*handle - 1];
    if (pthread_mutex_lock(&seen_executor_start_lock) != 0) abort();
    while (!slot->bound)
        pthread_cond_wait(&seen_executor_start_signal, &seen_executor_start_lock);
    pthread_mutex_unlock(&seen_executor_start_lock);
}

static void seen_executor_mark_started(SeenExecutorThreadSlot *slot) {
    if (!slot) return;
    if (pthread_mutex_lock(&seen_executor_start_lock) != 0) abort();
    slot->bound = 1;
    pthread_cond_broadcast(&seen_executor_start_signal);
    pthread_mutex_unlock(&seen_executor_start_lock);
}

/* Defined by seen_runtime.c (FEL-3116 thread-local globals); weak so this
 * file still links on its own in native ABI tests. */
extern void seen_run_thread_initializers(void) __attribute__((weak));

static void *seen_executor_os_entry(void *raw) {
    SeenExecutorThreadSlot *slot = raw;
    if (seen_run_thread_initializers) seen_run_thread_initializers();
    /* The slot is immutable between successful create and successful join. */
    seen_executor_owner = (uint64_t)slot->argument;
    seen_executor_worker_core = slot->core_lease;
    seen_executor_current_slot = slot;
    (void)slot->entry(slot->argument);
    /* An entry that never bound still releases a waiting creator. */
    seen_executor_mark_started(slot);
    seen_executor_current_slot = NULL;
    seen_executor_worker_core = 0;
    seen_executor_owner = 0;
    if (slot->core_lease != 0 &&
        seen_executor_core_release(&slot->core_lease) != SEEN_SYNC_OK)
        abort();
    return NULL;
}

static uint64_t seen_executor_thread_handle(uint32_t index,
                                           uint32_t generation) {
    return ((uint64_t)generation << 32) | ((uint64_t)index + 1);
}

static int32_t seen_executor_thread_create_impl(int64_t entry, int64_t argument,
    uint64_t core_lease, uint64_t stack_bytes, uint64_t *out_handle) {
    if (!out_handle || *out_handle != 0 || entry == 0 || argument == 0)
        return SEEN_SYNC_INVALID;
    if (stack_bytes < SEEN_EXECUTOR_MIN_STACK ||
        stack_bytes > SEEN_EXECUTOR_MAX_STACK || stack_bytes > SIZE_MAX)
        return SEEN_SYNC_LIMIT;

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return SEEN_SYNC_UNAVAILABLE;
    if (pthread_attr_setstacksize(&attr, (size_t)stack_bytes) != 0) {
        pthread_attr_destroy(&attr);
        return SEEN_SYNC_INVALID;
    }
    if (pthread_mutex_lock(&seen_executor_registry) != 0) {
        pthread_attr_destroy(&attr);
        return SEEN_SYNC_UNAVAILABLE;
    }
    uint32_t index;
    for (index = 0; index < SEEN_EXECUTOR_THREAD_SLOTS; ++index) {
        if (!seen_executor_threads[index].occupied &&
            seen_executor_threads[index].generation != UINT32_MAX) break;
    }
    if (index == SEEN_EXECUTOR_THREAD_SLOTS) {
        pthread_mutex_unlock(&seen_executor_registry);
        pthread_attr_destroy(&attr);
        return SEEN_SYNC_LIMIT;
    }
    if (seen_sync_fault_inject(SEEN_SYNC_FAULT_THREAD_CREATE)) {
        pthread_mutex_unlock(&seen_executor_registry);
        pthread_attr_destroy(&attr);
        return SEEN_SYNC_UNAVAILABLE;
    }
    SeenExecutorThreadSlot *slot = &seen_executor_threads[index];
    ++slot->generation;
    slot->entry = (SeenExecutorEntry)(uintptr_t)entry;
    slot->argument = argument;
    slot->core_lease = core_lease;
    slot->occupied = 1;
    slot->joining = 0;
    slot->bound = core_lease == 0;
    int result = pthread_create(&slot->thread, &attr, seen_executor_os_entry,
                                slot);
    pthread_attr_destroy(&attr);
    if (result != 0) {
        slot->occupied = 0;
        slot->entry = NULL;
        slot->argument = 0;
        slot->core_lease = 0;
        pthread_mutex_unlock(&seen_executor_registry);
        return result == EAGAIN ? SEEN_SYNC_LIMIT : SEEN_SYNC_UNAVAILABLE;
    }
    *out_handle = seen_executor_thread_handle(index, slot->generation);
    atomic_fetch_add_explicit(&seen_executor_thread_count, 1,
                               memory_order_relaxed);
    pthread_mutex_unlock(&seen_executor_registry);
    return SEEN_SYNC_OK;
}

int32_t seen_executor_thread_create(int64_t entry, int64_t argument,
    uint64_t stack_bytes, uint64_t *out_handle) {
    return seen_executor_thread_create_impl(entry, argument, 0, stack_bytes,
                                            out_handle);
}

#ifndef SEEN_EXECUTOR_CORE_SLOTS
#define SEEN_EXECUTOR_CORE_SLOTS 256U
#endif
#ifndef SEEN_EXECUTOR_MAX_CORE_REFS
#define SEEN_EXECUTOR_MAX_CORE_REFS UINT64_C(1048576)
#endif
/* The region query is weak solely for standalone ABI consumers. Missing
 * allocator provenance cannot prove nonregional storage: registration fails. */
extern int64_t seen_region_owns(void *) __attribute__((weak));
extern int64_t seen_link_owns_storage(void *) __attribute__((weak));
typedef struct SeenExecutorCoreSlot {
    int64_t payload;
    SeenExecutorCoreCleanup cleanup;
    uint64_t mutex;
    uint64_t condition;
    _Atomic uint64_t strong;
    uint32_t generation;
    int occupied;
} SeenExecutorCoreSlot;
static SeenExecutorCoreSlot seen_executor_cores[SEEN_EXECUTOR_CORE_SLOTS];
#ifndef SEEN_EXECUTOR_SYNC_SLOTS
#define SEEN_EXECUTOR_SYNC_SLOTS 1024U
#endif
#ifndef SEEN_EXECUTOR_MAX_SYNC_REFS
#define SEEN_EXECUTOR_MAX_SYNC_REFS UINT64_C(1048576)
#endif
typedef struct SeenExecutorSyncSlot {
    int64_t payload;
    SeenExecutorCoreCleanup cleanup;
    uint64_t core;
    _Atomic uint64_t strong;
    uint32_t generation;
    int32_t kind;
    int occupied;
} SeenExecutorSyncSlot;
static SeenExecutorSyncSlot seen_executor_sync_states[SEEN_EXECUTOR_SYNC_SLOTS];
static _Atomic uint64_t seen_executor_sync_count;
static pthread_mutex_t seen_executor_core_registry = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t seen_executor_core_count;

/* The callback's payload remains published until its child cleanup is done.
 * Immediately before freeing the source header, that exact callback may
 * unpublish the address. The occupied control is still reserved until return.
 * A stack of TLS frames supports reentrant finalizers without granting other
 * threads or unrelated callbacks authority over this allocation. */
typedef struct SeenExecutorFinalizing {
    SeenExecutorCoreSlot *slot;
    int64_t payload;
    int finished;
    struct SeenExecutorFinalizing *previous;
} SeenExecutorFinalizing;
static _Thread_local SeenExecutorFinalizing *seen_executor_finalizing;
static void seen_executor_invoke_cleanup(SeenExecutorCoreSlot *slot,
    int64_t payload, SeenExecutorCoreCleanup cleanup) {
    SeenExecutorFinalizing frame = {slot, payload, 0, seen_executor_finalizing};
    seen_executor_finalizing = &frame;
    cleanup(payload);
    seen_executor_finalizing = frame.previous;
}
int32_t seen_executor_core_finish_cleanup(int64_t payload) {
    SeenExecutorFinalizing *frame = seen_executor_finalizing;
    if (!frame || frame->payload != payload || frame->finished)
        return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreSlot *slot = frame->slot;
    if (slot && (!slot->occupied || slot->payload != payload ||
        atomic_load_explicit(&slot->strong, memory_order_relaxed) != 0)) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_INVALID;
    }
    if (slot) slot->payload = 0;
    frame->finished = 1;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return SEEN_SYNC_OK;
}

/* Caller holds registry lock. A zero count is finalizing, never retainable. */
static SeenExecutorCoreSlot *seen_executor_core_slot(uint64_t lease) {
    uint32_t low = (uint32_t)lease;
    uint32_t generation = (uint32_t)(lease >> 32);
    if (!low || low > SEEN_EXECUTOR_CORE_SLOTS || !generation) return NULL;
    SeenExecutorCoreSlot *slot = &seen_executor_cores[low - 1];
    if (!slot->occupied || slot->generation != generation ||
        atomic_load_explicit(&slot->strong, memory_order_relaxed) == 0)
        return NULL;
    return slot;
}

int32_t seen_executor_core_register(int64_t payload, int64_t cleanup,
    uint64_t *out_lease) {
    if (!payload || !cleanup || !out_lease || *out_lease) return SEEN_SYNC_INVALID;
    if (!seen_region_owns || !seen_link_owns_storage) return SEEN_SYNC_UNSUPPORTED;
    if (seen_region_owns((void *)(uintptr_t)payload) ||
        seen_link_owns_storage((void *)(uintptr_t)payload)) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    for (uint32_t i = 0; i < SEEN_EXECUTOR_SYNC_SLOTS; ++i) {
        if (seen_executor_sync_states[i].occupied && seen_executor_sync_states[i].payload == payload) {
            pthread_mutex_unlock(&seen_executor_core_registry);
            return SEEN_SYNC_INVALID;
        }
    }
    uint32_t index = SEEN_EXECUTOR_CORE_SLOTS;
    for (uint32_t i = 0; i < SEEN_EXECUTOR_CORE_SLOTS; ++i) {
        SeenExecutorCoreSlot *slot = &seen_executor_cores[i];
        if (slot->occupied && slot->payload == payload) {
            pthread_mutex_unlock(&seen_executor_core_registry);
            return SEEN_SYNC_INVALID; /* never manufacture a second owner */
        }
        if (index == SEEN_EXECUTOR_CORE_SLOTS && !slot->occupied &&
            slot->generation != UINT32_MAX) index = i;
    }
    if (index == SEEN_EXECUTOR_CORE_SLOTS) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_LIMIT;
    }
    SeenExecutorCoreSlot *slot = &seen_executor_cores[index];
    ++slot->generation;
    slot->payload = payload;
    slot->cleanup = (SeenExecutorCoreCleanup)(uintptr_t)cleanup;
    slot->mutex = 0;
    slot->condition = 0;
    atomic_store_explicit(&slot->strong, 1, memory_order_relaxed);
    slot->occupied = 1;
    *out_lease = seen_executor_thread_handle(index, slot->generation);
    atomic_fetch_add_explicit(&seen_executor_core_count, 1, memory_order_relaxed);
    pthread_mutex_unlock(&seen_executor_core_registry);
    return SEEN_SYNC_OK;
}

int32_t seen_executor_core_adopt(int64_t payload, int64_t cleanup,
    uint64_t *out_lease) {
    if (!payload || !cleanup || !out_lease || *out_lease) abort();
    int32_t status = seen_executor_core_register(payload, cleanup, out_lease);
    if (status == SEEN_SYNC_OK) return status;
    /* INVALID includes an already-registered owner, so invoking cleanup could
     * free another live control's payload. This violates consuming adoption's
     * unique-owner precondition: fail closed without touching that owner. */
    if (status == SEEN_SYNC_INVALID) abort();
    seen_executor_invoke_cleanup(NULL, payload,
        (SeenExecutorCoreCleanup)(uintptr_t)cleanup);
    return status;
}

int32_t seen_executor_core_retain(uint64_t lease, uint64_t *out_lease) {
    if (!out_lease || *out_lease) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreSlot *slot = seen_executor_core_slot(lease);
    int32_t status = SEEN_SYNC_INVALID;
    if (slot) {
        uint64_t count = atomic_load_explicit(&slot->strong, memory_order_relaxed);
        status = SEEN_SYNC_LIMIT;
        if (count < SEEN_EXECUTOR_MAX_CORE_REFS) {
            atomic_fetch_add_explicit(&slot->strong, 1, memory_order_relaxed);
            *out_lease = lease;
            status = SEEN_SYNC_OK;
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}

int32_t seen_executor_core_view(uint64_t lease, int64_t *out_payload) {
    if (!out_payload || *out_payload) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreSlot *slot = seen_executor_core_slot(lease);
    if (slot) *out_payload = slot->payload;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return slot ? SEEN_SYNC_OK : SEEN_SYNC_INVALID;
}

int32_t seen_executor_core_release(uint64_t *lease) {
    if (!lease) return SEEN_SYNC_INVALID;
    if (!*lease) return SEEN_SYNC_OK;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreSlot *slot = seen_executor_core_slot(*lease);
    if (!slot) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_INVALID;
    }
    *lease = 0;
    uint64_t previous = atomic_fetch_sub_explicit(&slot->strong, 1,
                                                   memory_order_acq_rel);
    if (previous != 1) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_OK;
    }
    int64_t payload = slot->payload;
    SeenExecutorCoreCleanup cleanup = slot->cleanup;
    /* Keep occupied while callback runs: no duplicate registration of the
     * same live payload, and no slot reuse while finalization is in flight. */
    pthread_mutex_unlock(&seen_executor_core_registry);
    seen_executor_invoke_cleanup(slot, payload, cleanup);
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
    slot->payload = 0;
    slot->cleanup = NULL;
    slot->occupied = 0;
    atomic_fetch_sub_explicit(&seen_executor_core_count, 1, memory_order_relaxed);
    pthread_mutex_unlock(&seen_executor_core_registry);
    return SEEN_SYNC_OK;
}

uint64_t seen_executor_live_cores(void) {
    return atomic_load_explicit(&seen_executor_core_count, memory_order_relaxed);
}

#ifndef SEEN_EXECUTOR_CORE_LEASE_SLOTS
#define SEEN_EXECUTOR_CORE_LEASE_SLOTS 65536U
#endif
typedef struct SeenExecutorCoreLeaseSlot {
    uint64_t core;
    uint64_t sync; /* nonzero: independently counted sync state, never a Core */
    int64_t wrapper;
    uint32_t generation;
    uint32_t next_free;
    int guard_held;
    pthread_t guard_thread;
    /* A Join is itself one bound Core lease. Target ownership remains in
       its ticket; no source field can relabel the admitted target. */
    int join_state; /* 0 ordinary lease, 1 admitted, 2 transferred */
    int64_t join_slot, join_id, join_target;
} SeenExecutorCoreLeaseSlot;
static SeenExecutorCoreLeaseSlot
    seen_executor_core_leases[SEEN_EXECUTOR_CORE_LEASE_SLOTS];
static _Atomic uint64_t seen_executor_core_lease_count;
static uint32_t seen_executor_core_lease_unused;
static uint32_t seen_executor_core_lease_free; /* index + 1, zero is empty */
/* At most half full; actual wrapper identity prevents safe literal forgery.
 * No complete lease-table scan on normal construction or destruction. */
#define SEEN_EXECUTOR_LEASE_BINDINGS (SEEN_EXECUTOR_CORE_LEASE_SLOTS * 2U + 1U)
typedef struct SeenExecutorLeaseBinding {
    int64_t wrapper; /* zero empty; every live wrapper is a nonzero address */
    uint32_t slot;
} SeenExecutorLeaseBinding;
static SeenExecutorLeaseBinding
    seen_executor_lease_bindings[SEEN_EXECUTOR_LEASE_BINDINGS];
#ifdef SEEN_EXECUTOR_LEASE_TEST_METRICS
static uint64_t seen_executor_binding_probes;
uint64_t seen_executor_core_test_binding_probes(void) {
    return seen_executor_binding_probes;
}
#endif
static uint32_t seen_executor_binding_home(int64_t wrapper) {
    uint64_t hash = ((uint64_t)wrapper >> 3) * UINT64_C(11400714819323198485);
    return (uint32_t)(hash % SEEN_EXECUTOR_LEASE_BINDINGS);
}
static uint32_t seen_executor_binding_index(int64_t wrapper) {
    uint32_t start = seen_executor_binding_home(wrapper);
    for (uint32_t step = 0; step < SEEN_EXECUTOR_LEASE_BINDINGS; ++step) {
#ifdef SEEN_EXECUTOR_LEASE_TEST_METRICS
        ++seen_executor_binding_probes;
#endif
        uint32_t index = (start + step) % SEEN_EXECUTOR_LEASE_BINDINGS;
        int64_t value = seen_executor_lease_bindings[index].wrapper;
        if (value == wrapper || value == 0) return index;
    }
    return SEEN_EXECUTOR_LEASE_BINDINGS;
}
/* Back-shift deletion preserves probe chains without tombstones. A long
 * history of distinct wrapper addresses cannot fill the table with dead
 * entries or turn otherwise empty-table lookups into complete scans. */
static void seen_executor_binding_remove(uint32_t hole) {
    uint32_t next = (hole + 1) % SEEN_EXECUTOR_LEASE_BINDINGS;
    for (uint32_t step = 0; step < SEEN_EXECUTOR_LEASE_BINDINGS; ++step) {
        if (!seen_executor_lease_bindings[next].wrapper) {
            seen_executor_lease_bindings[hole] = (SeenExecutorLeaseBinding){0};
            return;
        }
        uint32_t home = seen_executor_binding_home(
            seen_executor_lease_bindings[next].wrapper);
        uint32_t to_hole = (hole + SEEN_EXECUTOR_LEASE_BINDINGS - home) %
                            SEEN_EXECUTOR_LEASE_BINDINGS;
        uint32_t to_next = (next + SEEN_EXECUTOR_LEASE_BINDINGS - home) %
                            SEEN_EXECUTOR_LEASE_BINDINGS;
        if (to_hole < to_next) {
            seen_executor_lease_bindings[hole] = seen_executor_lease_bindings[next];
            hole = next;
        }
        next = (next + 1) % SEEN_EXECUTOR_LEASE_BINDINGS;
    }
    abort(); /* registry cannot be full: at most half its entries are live */
}

static SeenExecutorCoreLeaseSlot *seen_executor_core_bound_slot(uint64_t bound,
    int64_t wrapper, int64_t payload) {
    uint32_t low = (uint32_t)bound;
    uint32_t generation = (uint32_t)(bound >> 32);
    if (!low || low > SEEN_EXECUTOR_CORE_LEASE_SLOTS || !generation || !wrapper)
        return NULL;
    SeenExecutorCoreLeaseSlot *lease = &seen_executor_core_leases[low - 1];
    if (lease->generation != generation || lease->wrapper != wrapper ||
        !lease->core || lease->sync) return NULL;
    SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
    return core && core->payload == payload ? lease : NULL;
}

/* One lock orders binding publication and final unbinding. No user callback
 * or payload dereference occurs under it. Exact wrapper identity is needed:
 * source class fields are public, so copying token fields is not retention. */
static int32_t seen_executor_core_bind_locked(uint64_t core, int64_t wrapper,
    uint64_t *out_bound) {
    if (wrapper == -1) return SEEN_SYNC_INVALID;
    uint32_t binding = seen_executor_binding_index(wrapper);
    if (binding == SEEN_EXECUTOR_LEASE_BINDINGS) return SEEN_SYNC_LIMIT;
    if (seen_executor_lease_bindings[binding].wrapper == wrapper)
        return SEEN_SYNC_INVALID;
    uint32_t available;
    if (seen_executor_core_lease_free) {
        available = seen_executor_core_lease_free - 1;
        seen_executor_core_lease_free =
            seen_executor_core_leases[available].next_free;
    } else {
        if (seen_executor_core_lease_unused == SEEN_EXECUTOR_CORE_LEASE_SLOTS)
            return SEEN_SYNC_LIMIT;
        available = seen_executor_core_lease_unused++;
    }
    SeenExecutorCoreLeaseSlot *lease = &seen_executor_core_leases[available];
    seen_executor_lease_bindings[binding].wrapper = wrapper;
    seen_executor_lease_bindings[binding].slot = available;
    ++lease->generation;
    lease->core = core;
    lease->sync = 0;
    lease->wrapper = wrapper;
    lease->guard_held = 0;
    lease->join_state = 0;
    lease->join_slot = lease->join_id = lease->join_target = 0;
    *out_bound = seen_executor_thread_handle(available, lease->generation);
    atomic_fetch_add_explicit(&seen_executor_core_lease_count, 1,
                               memory_order_relaxed);
    return SEEN_SYNC_OK;
}

int32_t seen_executor_core_bind(uint64_t *lease, int64_t wrapper,
    int64_t payload, uint64_t *out_bound) {
    if (!lease || !*lease || !wrapper || !out_bound || *out_bound)
        return SEEN_SYNC_INVALID;
    if (!seen_region_owns || !seen_link_owns_storage) return SEEN_SYNC_UNSUPPORTED;
    if (seen_region_owns((void *)(uintptr_t)wrapper) ||
        seen_link_owns_storage((void *)(uintptr_t)wrapper)) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreSlot *core = seen_executor_core_slot(*lease);
    int32_t status = SEEN_SYNC_INVALID;
    if (core && core->payload == payload) {
        status = seen_executor_core_bind_locked(*lease, wrapper, out_bound);
        if (status == SEEN_SYNC_OK) *lease = 0;
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}

int32_t seen_executor_core_clone_bound(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t new_wrapper, uint64_t *out_bound) {
    if (!new_wrapper || !out_bound || *out_bound) return SEEN_SYNC_INVALID;
    if (!seen_region_owns || !seen_link_owns_storage) return SEEN_SYNC_UNSUPPORTED;
    if (seen_region_owns((void *)(uintptr_t)new_wrapper) ||
        seen_link_owns_storage((void *)(uintptr_t)new_wrapper)) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, wrapper, payload);
    int32_t status = SEEN_SYNC_INVALID;
    if (lease) {
        SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
        status = SEEN_SYNC_LIMIT;
        if (atomic_load_explicit(&core->strong, memory_order_relaxed) <
            SEEN_EXECUTOR_MAX_CORE_REFS) {
            status = seen_executor_core_bind_locked(lease->core, new_wrapper,
                                                     out_bound);
            if (status == SEEN_SYNC_OK)
                atomic_fetch_add_explicit(&core->strong, 1, memory_order_relaxed);
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}

int32_t seen_executor_core_validate_bound(uint64_t bound, int64_t wrapper,
    int64_t payload) {
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    int valid = seen_executor_core_bound_slot(bound, wrapper, payload) != NULL;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return valid ? SEEN_SYNC_OK : SEEN_SYNC_INVALID;
}

int64_t seen_executor_core_view_bound(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    if (seen_executor_core_validate_bound(bound, wrapper, payload) != SEEN_SYNC_OK)
        abort();
    return payload;
}

int32_t seen_executor_core_release_bound(uint64_t *bound, int64_t wrapper,
    int64_t payload) {
    if (!bound) return SEEN_SYNC_INVALID;
    if (!*bound) return SEEN_SYNC_OK;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(*bound, wrapper, payload);
    if (!lease) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_INVALID;
    }
    if (lease->guard_held) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_BUSY;
    }
    uint64_t core = lease->core;
    uint32_t binding = seen_executor_binding_index(wrapper);
    if (binding == SEEN_EXECUTOR_LEASE_BINDINGS ||
        seen_executor_lease_bindings[binding].wrapper != wrapper ||
        &seen_executor_core_leases[seen_executor_lease_bindings[binding].slot] != lease)
        abort();
    seen_executor_binding_remove(binding);
    if (lease->generation != UINT32_MAX) {
        lease->next_free = seen_executor_core_lease_free;
        seen_executor_core_lease_free = (uint32_t)(lease - seen_executor_core_leases) + 1;
    }
    lease->core = 0;
    lease->wrapper = 0;
    lease->join_state = 0;
    lease->join_slot = lease->join_id = lease->join_target = 0;
    *bound = 0;
    atomic_fetch_sub_explicit(&seen_executor_core_lease_count, 1,
                               memory_order_relaxed);
    pthread_mutex_unlock(&seen_executor_core_registry);
    /* This detached record still owns exactly one count, so a concurrent
     * release of another wrapper cannot finalize its payload before us. */
    return seen_executor_core_release(&core);
}
/* Source construction alone supplies the actual closed Join<T> allocation
 * and its same-T admitted job. Canonical Join destruction revokes this exact
 * address before freeing its header, even if public scalar fields changed.
 * A new nominal Join at a reused address therefore has no old authority. */
static SeenExecutorCoreLeaseSlot *seen_executor_join_slot(int64_t wrapper) {
    if (!wrapper) return NULL;
    uint32_t index = seen_executor_binding_index(wrapper);
    if (index == SEEN_EXECUTOR_LEASE_BINDINGS ||
        seen_executor_lease_bindings[index].wrapper != wrapper) return NULL;
    SeenExecutorCoreLeaseSlot *lease = &seen_executor_core_leases[
        seen_executor_lease_bindings[index].slot];
    return lease->wrapper == wrapper && lease->join_state &&
        seen_executor_core_slot(lease->core) ? lease : NULL;
}
int32_t seen_executor_join_bind(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t join, int64_t slot, int64_t id, int64_t target) {
    if (slot < 0 || id <= 0 || !target) return SEEN_SYNC_INVALID;
    uint64_t created = 0;
    int32_t status = seen_executor_core_clone_bound(bound, wrapper, payload,
        join, &created);
    if (status != SEEN_SYNC_OK) return status;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(created, join, payload);
    if (!lease) abort();
    lease->join_slot = slot;
    lease->join_id = id;
    lease->join_target = target;
    lease->join_state = 1;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return SEEN_SYNC_OK;
}
static int32_t seen_executor_join_acquire(int64_t join, int64_t new_wrapper,
    uint64_t *out_bound, int64_t *out_payload, int64_t *out_slot,
    int64_t *out_id, int64_t *out_target, int consume) {
    if (!out_bound || *out_bound || !out_payload || *out_payload ||
        !out_slot || *out_slot || !out_id || *out_id ||
        !out_target || *out_target || !new_wrapper) return SEEN_SYNC_INVALID;
    if (!seen_region_owns || !seen_link_owns_storage) return SEEN_SYNC_UNSUPPORTED;
    if (seen_region_owns((void *)(uintptr_t)new_wrapper) ||
        seen_link_owns_storage((void *)(uintptr_t)new_wrapper)) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease = seen_executor_join_slot(join);
    int32_t status = SEEN_SYNC_INVALID;
    if (lease) {
        SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
        int64_t slot = lease->join_slot, id = lease->join_id;
        int64_t target = lease->join_target;
        status = SEEN_SYNC_LIMIT;
        if (consume) {
            uint32_t destination = seen_executor_binding_index(new_wrapper);
            if (destination < SEEN_EXECUTOR_LEASE_BINDINGS &&
                !seen_executor_lease_bindings[destination].wrapper) {
                uint32_t old = seen_executor_binding_index(join);
                seen_executor_binding_remove(old);
                destination = seen_executor_binding_index(new_wrapper);
                uint32_t index = (uint32_t)(lease - seen_executor_core_leases);
                seen_executor_lease_bindings[destination] =
                    (SeenExecutorLeaseBinding){new_wrapper, index};
                lease->wrapper = new_wrapper;
                lease->join_state = 0;
                lease->join_slot = lease->join_id = lease->join_target = 0;
                *out_bound = seen_executor_thread_handle(index, lease->generation);
                status = SEEN_SYNC_OK;
            } else { status = SEEN_SYNC_INVALID; }
        } else if (atomic_load_explicit(&core->strong, memory_order_relaxed) <
            SEEN_EXECUTOR_MAX_CORE_REFS) {
            status = seen_executor_core_bind_locked(lease->core, new_wrapper, out_bound);
            if (status == SEEN_SYNC_OK)
                atomic_fetch_add_explicit(&core->strong, 1, memory_order_relaxed);
        }
        if (status == SEEN_SYNC_OK) {
            *out_payload = core->payload;
            *out_slot = slot;
            *out_id = id;
            *out_target = target;
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}
int32_t seen_executor_join_clone(int64_t join, int64_t new_wrapper,
    uint64_t *out_bound, int64_t *out_payload, int64_t *out_slot,
    int64_t *out_id, int64_t *out_target) {
    return seen_executor_join_acquire(join, new_wrapper, out_bound, out_payload,
        out_slot, out_id, out_target, 0);
}
int32_t seen_executor_join_take(int64_t join, int64_t new_wrapper,
    uint64_t *out_bound, int64_t *out_payload, int64_t *out_slot,
    int64_t *out_id, int64_t *out_target) {
    return seen_executor_join_acquire(join, new_wrapper, out_bound, out_payload,
        out_slot, out_id, out_target, 1);
}
int32_t seen_executor_join_finish(int64_t join, int64_t slot, int64_t id,
    int64_t target) {
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease = seen_executor_join_slot(join);
    int32_t status = SEEN_SYNC_INVALID;
    if (lease && lease->join_state == 1 && lease->join_slot == slot &&
        lease->join_id == id && lease->join_target == target && target) {
        lease->join_state = 2;
        lease->join_target = 0;
        status = SEEN_SYNC_OK;
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}
int32_t seen_executor_join_release(int64_t join) {
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease = seen_executor_join_slot(join);
    if (!lease) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_INVALID;
    }
    uint64_t bound = seen_executor_thread_handle(
        (uint32_t)(lease - seen_executor_core_leases), lease->generation);
    int64_t payload = seen_executor_core_slot(lease->core)->payload;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return seen_executor_core_release_bound(&bound, join, payload);
}

int32_t seen_executor_core_set_mutex(uint64_t bound, int64_t wrapper,
    int64_t payload, uint64_t mutex) {
    if (!mutex) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, wrapper, payload);
    int32_t status = SEEN_SYNC_INVALID;
    if (lease) {
        SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
        if (!core->mutex) { core->mutex = mutex; status = SEEN_SYNC_OK; }
        else if (core->mutex == mutex) { status = SEEN_SYNC_OK; }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}

int32_t seen_executor_core_set_condition(uint64_t bound, int64_t wrapper,
    int64_t payload, uint64_t condition) {
    if (!condition) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, wrapper, payload);
    int32_t status = SEEN_SYNC_INVALID;
    if (lease) {
        SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
        if (!core->condition) { core->condition = condition; status = SEEN_SYNC_OK; }
        else if (core->condition == condition) { status = SEEN_SYNC_OK; }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}

static int32_t seen_executor_core_guard_sync(int64_t guard, uint64_t bound,
    int64_t payload, int waiting, int64_t deadline) {
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, guard, payload);
    if (!lease || lease->guard_held != 1 ||
        !pthread_equal(lease->guard_thread, pthread_self())) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_INVALID;
    }
    SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
    uint64_t condition = core->condition, mutex = core->mutex;
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (!condition) return SEEN_SYNC_INVALID;
    /* A Source Core ref must end before this wait. It returns with the
     * mutex reacquired; only then may the guard yield a new exclusive ref. */
    return waiting ? seen_sync_condition_wait_until(condition, mutex, deadline)
                   : seen_sync_condition_notify_all(condition);
}
int32_t seen_executor_core_guard_notify(int64_t guard, uint64_t bound,
    int64_t payload) {
    return seen_executor_core_guard_sync(guard, bound, payload, 0, 0);
}
int32_t seen_executor_core_guard_wait(int64_t guard, uint64_t bound,
    int64_t payload, int64_t deadline) {
    return seen_executor_core_guard_sync(guard, bound, payload, 1, deadline);
}

int32_t seen_executor_core_guard_acquire(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t guard, int64_t deadline, uint64_t *out_bound) {
    int32_t status = seen_executor_core_clone_bound(bound, wrapper, payload,
                                                    guard, out_bound);
    if (status != SEEN_SYNC_OK) return status;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(*out_bound, guard, payload);
    SeenExecutorCoreSlot *core = lease ? seen_executor_core_slot(lease->core) : NULL;
    uint64_t mutex = core ? core->mutex : 0;
    pthread_mutex_unlock(&seen_executor_core_registry);
    status = mutex ? seen_sync_mutex_lock_until(mutex, deadline) : SEEN_SYNC_INVALID;
    if (status == SEEN_SYNC_OK) {
        if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
        lease = seen_executor_core_bound_slot(*out_bound, guard, payload);
        if (!lease) abort();
        lease->guard_thread = pthread_self();
        lease->guard_held = 1;
        pthread_mutex_unlock(&seen_executor_core_registry);
    } else if (seen_executor_core_release_bound(out_bound, guard, payload) !=
                 SEEN_SYNC_OK) abort();
    return status;
}

int64_t seen_executor_core_guard_view(int64_t guard, uint64_t bound,
    int64_t payload) {
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, guard, payload);
    int valid = lease && lease->guard_held == 1 &&
        pthread_equal(lease->guard_thread, pthread_self());
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (!valid) abort();
    return payload;
}

int32_t seen_executor_core_guard_release(uint64_t *bound, int64_t guard,
    int64_t payload) {
    if (!bound) return SEEN_SYNC_INVALID;
    if (!*bound) return SEEN_SYNC_OK;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(*bound, guard, payload);
    if (!lease || lease->guard_held != 1 ||
        !pthread_equal(lease->guard_thread, pthread_self())) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_INVALID;
    }
    SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
    uint64_t mutex = core->mutex;
    /* No payload access can outlive this caller-owned guard. It remains an
     * owning strong count throughout unlock and until unbinding completes. */
    pthread_mutex_unlock(&seen_executor_core_registry);
    int32_t status = seen_sync_mutex_unlock(mutex);
    if (status != SEEN_SYNC_OK) return status;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
    lease = seen_executor_core_bound_slot(*bound, guard, payload);
    if (!lease) abort();
    lease->guard_held = 0;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return seen_executor_core_release_bound(bound, guard, payload);
}

static int32_t seen_executor_core_lease_lock_impl(int64_t wrapper,
    uint64_t bound, int64_t payload, int64_t deadline);

/* Lease locks whose failure the caller reports (fault site lease_lock). */
int32_t seen_executor_core_lease_lock(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline) {
    if (seen_sync_fault_inject(SEEN_SYNC_FAULT_LEASE_LOCK))
        return SEEN_SYNC_UNAVAILABLE;
    return seen_executor_core_lease_lock_impl(wrapper, bound, payload, deadline);
}

/* The untimed entry the executor treats as infallible (enterState). */
int32_t seen_executor_core_lease_lock_required(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline) {
    return seen_executor_core_lease_lock_impl(wrapper, bound, payload, deadline);
}

static int32_t seen_executor_core_lease_lock_impl(int64_t wrapper,
    uint64_t bound, int64_t payload, int64_t deadline) {
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, wrapper, payload);
    if (!lease || lease->guard_held) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return lease ? SEEN_SYNC_BUSY : SEEN_SYNC_INVALID;
    }
    SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
    uint64_t mutex = core->mutex;
    /* Prevent destruction while waiting; no exclusive view exists yet. */
    lease->guard_thread = pthread_self();
    lease->guard_held = -1;
    pthread_mutex_unlock(&seen_executor_core_registry);
    int32_t status = mutex ? seen_sync_mutex_lock_until_uninjected(mutex, deadline)
                           : SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
    lease = seen_executor_core_bound_slot(bound, wrapper, payload);
    if (!lease || lease->guard_held != -1) abort();
    lease->guard_held = status == SEEN_SYNC_OK ? 1 : 0;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}
int32_t seen_executor_core_lease_unlock(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, wrapper, payload);
    if (!lease || lease->guard_held != 1 ||
        !pthread_equal(lease->guard_thread, pthread_self())) {
        pthread_mutex_unlock(&seen_executor_core_registry);
        return SEEN_SYNC_INVALID;
    }
    SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
    uint64_t mutex = core->mutex;
    pthread_mutex_unlock(&seen_executor_core_registry);
    int32_t status = seen_sync_mutex_unlock(mutex);
    if (status != SEEN_SYNC_OK) return status;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0) abort();
    lease = seen_executor_core_bound_slot(bound, wrapper, payload);
    if (!lease) abort();
    lease->guard_held = 0;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return SEEN_SYNC_OK;
}
int64_t seen_executor_core_lease_locked_view(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    return seen_executor_core_guard_view(wrapper, bound, payload);
}
int32_t seen_executor_core_lease_wait(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline) {
    /* A worker's first idle wait completes its start: its lease, view and
     * scheduling allocations exist, so its creator may hand out the pool. */
    if (seen_executor_current_slot && !seen_executor_current_slot->bound)
        seen_executor_mark_started(seen_executor_current_slot);
    return seen_executor_core_guard_wait(wrapper, bound, payload, deadline);
}
int32_t seen_executor_core_lease_notify(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    return seen_executor_core_guard_notify(wrapper, bound, payload);
}
int32_t seen_executor_thread_create_bound(int64_t entry, int64_t wrapper,
    uint64_t bound, int64_t payload, uint64_t stack_bytes, uint64_t *out_handle) {
    if (!out_handle || *out_handle) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, wrapper, payload);
    uint64_t owned = 0;
    int32_t status = SEEN_SYNC_INVALID;
    if (lease) {
        SeenExecutorCoreSlot *core = seen_executor_core_slot(lease->core);
        status = SEEN_SYNC_LIMIT;
        if (atomic_load_explicit(&core->strong, memory_order_relaxed) <
            SEEN_EXECUTOR_MAX_CORE_REFS) {
            owned = lease->core;
            atomic_fetch_add_explicit(&core->strong, 1, memory_order_relaxed);
            status = SEEN_SYNC_OK;
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (status != SEEN_SYNC_OK) return status;
    status = seen_executor_thread_create_impl(entry, payload, owned,
        stack_bytes, out_handle);
    if (status != SEEN_SYNC_OK && seen_executor_core_release(&owned) != SEEN_SYNC_OK)
        abort();
    if (status == SEEN_SYNC_OK) seen_executor_await_started(out_handle);
    return status;
}
int32_t seen_executor_core_bind_worker(int64_t wrapper, int64_t payload,
    uint64_t *out_bound) {
    if (!wrapper || !out_bound || *out_bound ||
        !seen_executor_worker_core || seen_executor_owner != (uint64_t)payload)
        return SEEN_SYNC_INVALID;
    if (!seen_region_owns || !seen_link_owns_storage) return SEEN_SYNC_UNSUPPORTED;
    if (seen_region_owns((void *)(uintptr_t)wrapper) ||
        seen_link_owns_storage((void *)(uintptr_t)wrapper)) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreSlot *core = seen_executor_core_slot(seen_executor_worker_core);
    int32_t status = SEEN_SYNC_INVALID;
    if (core && core->payload == payload) {
        status = SEEN_SYNC_LIMIT;
        if (atomic_load_explicit(&core->strong, memory_order_relaxed) <
            SEEN_EXECUTOR_MAX_CORE_REFS) {
            status = seen_executor_core_bind_locked(seen_executor_worker_core,
                wrapper, out_bound);
            if (status == SEEN_SYNC_OK)
                atomic_fetch_add_explicit(&core->strong, 1, memory_order_relaxed);
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}
/* Source helpDepth is validated <=64, with the initial depth-zero frame. */
#define SEEN_EXECUTOR_CONTEXT_DEPTH 65U
typedef struct SeenExecutorContextFrame {
    int64_t wrapper, payload, context, operation, ticket, slot, id, depth;
    int64_t previous_task;
    uint64_t bound;
} SeenExecutorContextFrame;
static _Thread_local SeenExecutorContextFrame
    seen_executor_contexts[SEEN_EXECUTOR_CONTEXT_DEPTH];
static _Thread_local uint32_t seen_executor_context_depth;
int32_t seen_executor_context_enter(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t context, int64_t operation, int64_t ticket,
    int64_t slot, int64_t id, int64_t depth) {
    if (!context || !operation || !ticket || slot < 0 || id <= 0 || depth < 0 ||
        depth >= SEEN_EXECUTOR_CONTEXT_DEPTH ||
        seen_executor_context_depth == SEEN_EXECUTOR_CONTEXT_DEPTH ||
        seen_executor_owner != (uint64_t)payload) return SEEN_SYNC_INVALID;
    if (slot > INT64_MAX / 128 - 1) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease =
        seen_executor_core_bound_slot(bound, wrapper, payload);
    int valid = lease && lease->guard_held == 0;
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (!valid) return SEEN_SYNC_INVALID;
    SeenExecutorContextFrame *frame =
        &seen_executor_contexts[seen_executor_context_depth++];
    *frame = (SeenExecutorContextFrame){wrapper, payload, context, operation,
        ticket, slot, id, depth, seen_executor_task, bound};
    seen_executor_task = (slot + 1) * 128 + depth;
    return SEEN_SYNC_OK;
}
int32_t seen_executor_context_leave(int64_t context) {
    if (!seen_executor_context_depth) return SEEN_SYNC_INVALID;
    SeenExecutorContextFrame *frame =
        &seen_executor_contexts[seen_executor_context_depth - 1];
    if (frame->context != context) return SEEN_SYNC_INVALID;
    seen_executor_task = frame->previous_task;
    *frame = (SeenExecutorContextFrame){0};
    --seen_executor_context_depth;
    return SEEN_SYNC_OK;
}
int32_t seen_executor_context_current(int64_t context, int64_t payload,
    int64_t slot, int64_t id, int64_t depth) {
    if (!seen_executor_context_depth) return 0;
    SeenExecutorContextFrame *frame =
        &seen_executor_contexts[seen_executor_context_depth - 1];
    return frame->context == context && frame->payload == payload &&
        frame->slot == slot && frame->id == id && frame->depth == depth;
}
int64_t seen_executor_context_operation(int64_t context) {
    if (!seen_executor_context_depth) abort();
    SeenExecutorContextFrame *frame =
        &seen_executor_contexts[seen_executor_context_depth - 1];
    if (frame->context != context) abort();
    return frame->operation;
}
int64_t seen_executor_context_ticket(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    if (!seen_executor_context_depth) abort();
    SeenExecutorContextFrame *frame =
        &seen_executor_contexts[seen_executor_context_depth - 1];
    if (frame->wrapper != wrapper || frame->bound != bound ||
        frame->payload != payload) abort();
    if (seen_executor_core_validate_bound(bound, wrapper, payload) != SEEN_SYNC_OK)
        abort();
    return frame->ticket;
}
uint64_t seen_executor_live_core_leases(void) {
    return atomic_load_explicit(&seen_executor_core_lease_count,
                                memory_order_relaxed);
}

int32_t seen_executor_thread_create_leased(int64_t entry, uint64_t lease,
    uint64_t stack_bytes, uint64_t *out_handle) {
    uint64_t worker = 0;
    int32_t status = seen_executor_core_retain(lease, &worker);
    if (status != SEEN_SYNC_OK) return status;
    int64_t payload = 0;
    status = seen_executor_core_view(worker, &payload);
    if (status == SEEN_SYNC_OK)
        status = seen_executor_thread_create_impl(entry, payload, worker,
                                                  stack_bytes, out_handle);
    if (status != SEEN_SYNC_OK &&
        seen_executor_core_release(&worker) != SEEN_SYNC_OK) abort();
    if (status == SEEN_SYNC_OK) seen_executor_await_started(out_handle);
    return status;
}

int32_t seen_executor_thread_join(uint64_t *handle) {
    if (!handle) return SEEN_SYNC_INVALID;
    if (*handle == 0) return SEEN_SYNC_OK;
    uint64_t value = *handle;
    uint32_t low = (uint32_t)value;
    uint32_t generation = (uint32_t)(value >> 32);
    if (low == 0 || low > SEEN_EXECUTOR_THREAD_SLOTS || generation == 0)
        return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_registry) != 0)
        return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorThreadSlot *slot = &seen_executor_threads[low - 1];
    if (!slot->occupied || slot->generation != generation ||
        pthread_equal(slot->thread, pthread_self())) {
        pthread_mutex_unlock(&seen_executor_registry);
        return SEEN_SYNC_INVALID;
    }
    if (slot->joining) {
        pthread_mutex_unlock(&seen_executor_registry);
        return SEEN_SYNC_BUSY;
    }
    /* A failed native join keeps the handle and slot for a retry. */
    if (seen_sync_fault_inject(SEEN_SYNC_FAULT_THREAD_JOIN)) {
        pthread_mutex_unlock(&seen_executor_registry);
        return SEEN_SYNC_UNAVAILABLE;
    }
    slot->joining = 1;
    pthread_t thread = slot->thread;
    pthread_mutex_unlock(&seen_executor_registry);
    int result = pthread_join(thread, NULL);
    pthread_mutex_lock(&seen_executor_registry);
    if (result != 0) {
        /* Preserve the sole joinable owner for explicit retry. */
        slot->joining = 0;
        pthread_mutex_unlock(&seen_executor_registry);
        return SEEN_SYNC_UNAVAILABLE;
    }
    slot->entry = NULL;
    slot->argument = 0;
    slot->occupied = 0;
    slot->joining = 0;
    *handle = 0;
    atomic_fetch_sub_explicit(&seen_executor_thread_count, 1,
                               memory_order_relaxed);
    pthread_mutex_unlock(&seen_executor_registry);
    return SEEN_SYNC_OK;
}

#if defined(__linux__)
/* Fixed ABI geometry only. Selection/fallback and resource budgets are Seen. */
static int32_t seen_executor_placement_bounds(int32_t cpu, int32_t node) {
    if (cpu < -1 || node < -1) return SEEN_SYNC_INVALID;
    if (cpu >= CPU_SETSIZE || node >= (int32_t)(sizeof(unsigned long) * CHAR_BIT))
        return SEEN_SYNC_UNSUPPORTED;
    return SEEN_SYNC_OK;
}

int32_t seen_executor_validate_placement(int32_t cpu, int32_t node) {
    int32_t checked = seen_executor_placement_bounds(cpu, node);
    if (checked != SEEN_SYNC_OK) return checked;
    if (cpu >= 0) {
        cpu_set_t allowed;
        if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0)
            return SEEN_SYNC_UNAVAILABLE;
        if (!CPU_ISSET(cpu, &allowed)) return SEEN_SYNC_UNAVAILABLE;
    }
    if (node >= 0) {
#if defined(SYS_get_mempolicy)
        unsigned long allowed = 0;
        if (syscall(SYS_get_mempolicy, NULL, &allowed,
                    sizeof(allowed) * CHAR_BIT, NULL, MPOL_F_MEMS_ALLOWED) != 0)
            return errno == ENOSYS ? SEEN_SYNC_UNSUPPORTED : SEEN_SYNC_UNAVAILABLE;
        if (!(allowed & (1UL << (unsigned)node))) return SEEN_SYNC_UNAVAILABLE;
#else
        return SEEN_SYNC_UNSUPPORTED;
#endif
    }
    return SEEN_SYNC_OK;
}

int32_t seen_executor_apply_placement(int32_t cpu, int32_t node) {
    int32_t checked = seen_executor_placement_bounds(cpu, node);
    if (checked != SEEN_SYNC_OK) return checked;
    if (node >= 0) {
#if defined(SYS_set_mempolicy)
        unsigned long mask = 1UL << (unsigned)node;
        if (syscall(SYS_set_mempolicy, MPOL_BIND, &mask,
                    sizeof(mask) * CHAR_BIT) != 0)
            return errno == ENOSYS ? SEEN_SYNC_UNSUPPORTED : SEEN_SYNC_UNAVAILABLE;
#else
        return SEEN_SYNC_UNSUPPORTED;
#endif
    }
    if (cpu >= 0) {
        cpu_set_t mask;
        CPU_ZERO(&mask);
        CPU_SET(cpu, &mask);
        /* The kernel enforces the current process cpuset. The caller may
         * deliberately change a worker's previous task affinity. */
        if (sched_setaffinity(0, sizeof(mask), &mask) != 0)
            return SEEN_SYNC_UNAVAILABLE;
    }
    return SEEN_SYNC_OK;
}

#else
int32_t seen_executor_validate_placement(int32_t cpu, int32_t node) {
    if (cpu < -1 || node < -1) return SEEN_SYNC_INVALID;
    return cpu == -1 && node == -1 ? SEEN_SYNC_OK : SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_apply_placement(int32_t cpu, int32_t node) {
    return seen_executor_validate_placement(cpu, node);
}
#endif

/* Independently counted synchronization predicate state. These records own
 * one Source payload, never copies of its fields. All wrapper records use
 * the same address/generation authority as Core leases, with an explicit
 * disjoint tag. State callbacks run outside the registry mutex. */
static SeenExecutorSyncSlot *seen_executor_sync_slot(uint64_t token) {
    uint32_t low = (uint32_t)token, gen = (uint32_t)(token >> 32);
    if (!low || low > SEEN_EXECUTOR_SYNC_SLOTS || !gen) return NULL;
    SeenExecutorSyncSlot *slot = &seen_executor_sync_states[low - 1];
    return slot->occupied && slot->generation == gen &&
        atomic_load_explicit(&slot->strong, memory_order_relaxed) ? slot : NULL;
}
static SeenExecutorCoreLeaseSlot *seen_executor_sync_bound(uint64_t bound,
    int64_t wrapper, int64_t payload, int32_t kind) {
    uint32_t low = (uint32_t)bound, gen = (uint32_t)(bound >> 32);
    if (!low || low > SEEN_EXECUTOR_CORE_LEASE_SLOTS || !gen || !wrapper) return NULL;
    SeenExecutorCoreLeaseSlot *lease = &seen_executor_core_leases[low - 1];
    if (lease->generation != gen || lease->wrapper != wrapper || !lease->sync) return NULL;
    SeenExecutorSyncSlot *slot = seen_executor_sync_slot(lease->sync);
    return slot && slot->payload == payload && slot->kind == kind ? lease : NULL;
}
static void seen_executor_sync_unbind(SeenExecutorCoreLeaseSlot *lease) {
    uint32_t binding = seen_executor_binding_index(lease->wrapper);
    if (binding == SEEN_EXECUTOR_LEASE_BINDINGS ||
        seen_executor_lease_bindings[binding].wrapper != lease->wrapper ||
        &seen_executor_core_leases[seen_executor_lease_bindings[binding].slot] != lease) abort();
    seen_executor_binding_remove(binding);
    if (lease->generation != UINT32_MAX) {
        lease->next_free = seen_executor_core_lease_free;
        seen_executor_core_lease_free = (uint32_t)(lease - seen_executor_core_leases) + 1;
    }
    lease->core = lease->sync = 0; lease->wrapper = 0;
    atomic_fetch_sub_explicit(&seen_executor_core_lease_count, 1, memory_order_relaxed);
}
typedef struct SeenExecutorSyncFinalizing {
    SeenExecutorSyncSlot *slot;
    int64_t payload;
    int finished;
    struct SeenExecutorSyncFinalizing *previous;
} SeenExecutorSyncFinalizing;
static _Thread_local SeenExecutorSyncFinalizing *seen_executor_sync_finalizing;
static void seen_executor_sync_cleanup(SeenExecutorSyncSlot *slot,
    int64_t payload, SeenExecutorCoreCleanup cleanup) {
    SeenExecutorSyncFinalizing frame = {slot, payload, 0, seen_executor_sync_finalizing};
    seen_executor_sync_finalizing = &frame;
    cleanup(payload);
    /* The callback must unpublish immediately before its actual header free.
     * Do not silently accept a callback that skipped that lifetime boundary. */
    if (!frame.finished) abort();
    seen_executor_sync_finalizing = frame.previous;
}
int32_t seen_executor_sync_finish_cleanup(int64_t payload) {
    SeenExecutorSyncFinalizing *frame = seen_executor_sync_finalizing;
    if (!frame || frame->payload != payload || frame->finished) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry)) return SEEN_SYNC_UNAVAILABLE;
    if (frame->slot) {
        if (!frame->slot->occupied || frame->slot->payload != payload ||
            atomic_load_explicit(&frame->slot->strong, memory_order_relaxed)) abort();
        frame->slot->payload = 0;
    }
    frame->finished = 1;
    pthread_mutex_unlock(&seen_executor_core_registry);
    return SEEN_SYNC_OK;
}
static int seen_executor_sync_coreless(int32_t kind) {
    return kind == SEEN_EXECUTOR_SYNC_ATOMIC || kind == SEEN_EXECUTOR_SYNC_ARC;
}
int32_t seen_executor_sync_adopt(int64_t payload, int64_t cleanup, int32_t kind,
    uint64_t core_bound, int64_t core_wrapper, int64_t core_payload,
    int64_t wrapper, uint64_t *out_bound) {
    if (!payload || !cleanup || !wrapper || !out_bound || *out_bound ||
        kind < SEEN_EXECUTOR_SYNC_QUEUE || kind > SEEN_EXECUTOR_SYNC_ARC) abort();
    if (!seen_region_owns || !seen_link_owns_storage) {
        seen_executor_sync_cleanup(NULL, payload, (SeenExecutorCoreCleanup)(uintptr_t)cleanup);
        return SEEN_SYNC_UNSUPPORTED;
    }
    if (seen_region_owns((void *)(uintptr_t)payload) ||
        seen_link_owns_storage((void *)(uintptr_t)payload) ||
        seen_region_owns((void *)(uintptr_t)wrapper) ||
        seen_link_owns_storage((void *)(uintptr_t)wrapper)) abort();
    if (pthread_mutex_lock(&seen_executor_core_registry)) {
        seen_executor_sync_cleanup(NULL, payload, (SeenExecutorCoreCleanup)(uintptr_t)cleanup);
        return SEEN_SYNC_UNAVAILABLE;
    }
    uint64_t core_id = 0;
    if (!seen_executor_sync_coreless(kind)) {
        SeenExecutorCoreLeaseSlot *root = seen_executor_core_bound_slot(core_bound, core_wrapper, core_payload);
        if (!root) abort();
        core_id = root->core;
    }
    uint32_t available = SEEN_EXECUTOR_SYNC_SLOTS;
    for (uint32_t i = 0; i < SEEN_EXECUTOR_SYNC_SLOTS; ++i) {
        SeenExecutorSyncSlot *slot = &seen_executor_sync_states[i];
        if (slot->occupied && slot->payload == payload) abort();
        if (available == SEEN_EXECUTOR_SYNC_SLOTS && !slot->occupied && slot->generation != UINT32_MAX) available = i;
    }
    for (uint32_t i = 0; i < SEEN_EXECUTOR_CORE_SLOTS; ++i)
        if (seen_executor_cores[i].occupied && seen_executor_cores[i].payload == payload) abort();
    int32_t status = SEEN_SYNC_LIMIT;
    if (available < SEEN_EXECUTOR_SYNC_SLOTS) {
        status = seen_executor_core_bind_locked(core_id, wrapper, out_bound);
        if (status == SEEN_SYNC_OK) {
            SeenExecutorSyncSlot *slot = &seen_executor_sync_states[available];
            ++slot->generation; slot->payload = payload; slot->core = core_id;
            slot->cleanup = (SeenExecutorCoreCleanup)(uintptr_t)cleanup;
            slot->kind = kind; slot->occupied = 1;
            atomic_store_explicit(&slot->strong, 1, memory_order_relaxed);
            seen_executor_core_leases[(uint32_t)*out_bound - 1].sync =
                seen_executor_thread_handle(available, slot->generation);
            atomic_fetch_add_explicit(&seen_executor_sync_count, 1, memory_order_relaxed);
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (status != SEEN_SYNC_OK)
        seen_executor_sync_cleanup(NULL, payload, (SeenExecutorCoreCleanup)(uintptr_t)cleanup);
    return status;
}
int32_t seen_executor_sync_clone(uint64_t bound, int64_t wrapper,
    int64_t payload, int32_t kind, int64_t new_wrapper, uint64_t *out_bound) {
    if (!new_wrapper || !out_bound || *out_bound || !seen_region_owns || !seen_link_owns_storage)
        return SEEN_SYNC_INVALID;
    if (seen_region_owns((void *)(uintptr_t)new_wrapper) || seen_link_owns_storage((void *)(uintptr_t)new_wrapper))
        return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry)) return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease = seen_executor_sync_bound(bound, wrapper, payload, kind);
    int32_t status = SEEN_SYNC_INVALID;
    if (lease) {
        SeenExecutorSyncSlot *slot = seen_executor_sync_slot(lease->sync);
        status = SEEN_SYNC_LIMIT;
        if (atomic_load_explicit(&slot->strong, memory_order_relaxed) < SEEN_EXECUTOR_MAX_SYNC_REFS) {
            status = seen_executor_core_bind_locked(slot->core, new_wrapper, out_bound);
            if (status == SEEN_SYNC_OK) {
                seen_executor_core_leases[(uint32_t)*out_bound - 1].sync = lease->sync;
                atomic_fetch_add_explicit(&slot->strong, 1, memory_order_relaxed);
            }
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}
int32_t seen_executor_sync_release(int64_t wrapper, int32_t kind) {
    if (!wrapper) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry)) return SEEN_SYNC_UNAVAILABLE;
    uint32_t binding = seen_executor_binding_index(wrapper);
    if (binding == SEEN_EXECUTOR_LEASE_BINDINGS) abort();
    if (!seen_executor_lease_bindings[binding].wrapper) {
        pthread_mutex_unlock(&seen_executor_core_registry); return SEEN_SYNC_OK;
    }
    SeenExecutorCoreLeaseSlot *lease = &seen_executor_core_leases[seen_executor_lease_bindings[binding].slot];
    SeenExecutorSyncSlot *slot = seen_executor_sync_slot(lease->sync);
    if (!slot || slot->kind != kind || lease->wrapper != wrapper) {
        pthread_mutex_unlock(&seen_executor_core_registry); return SEEN_SYNC_INVALID;
    }
    seen_executor_sync_unbind(lease);
    uint64_t prior = atomic_fetch_sub_explicit(&slot->strong, 1, memory_order_acq_rel);
    if (prior != 1) { pthread_mutex_unlock(&seen_executor_core_registry); return SEEN_SYNC_OK; }
    int64_t payload = slot->payload; SeenExecutorCoreCleanup cleanup = slot->cleanup;
    pthread_mutex_unlock(&seen_executor_core_registry);
    seen_executor_sync_cleanup(slot, payload, cleanup);
    if (pthread_mutex_lock(&seen_executor_core_registry)) abort();
    slot->payload = 0; slot->cleanup = NULL; slot->occupied = 0; slot->core = 0;
    atomic_fetch_sub_explicit(&seen_executor_sync_count, 1, memory_order_relaxed);
    pthread_mutex_unlock(&seen_executor_core_registry);
    return SEEN_SYNC_OK;
}
int32_t seen_executor_sync_core_clone(uint64_t bound, int64_t wrapper,
    int64_t payload, int32_t kind, int64_t new_wrapper, uint64_t *out_bound,
    int64_t *out_payload) {
    if (!new_wrapper || !out_bound || *out_bound || !out_payload || *out_payload ||
        !seen_region_owns || !seen_link_owns_storage) return SEEN_SYNC_INVALID;
    if (seen_region_owns((void *)(uintptr_t)new_wrapper) || seen_link_owns_storage((void *)(uintptr_t)new_wrapper)) return SEEN_SYNC_INVALID;
    if (pthread_mutex_lock(&seen_executor_core_registry)) return SEEN_SYNC_UNAVAILABLE;
    SeenExecutorCoreLeaseSlot *lease = seen_executor_sync_bound(bound, wrapper, payload, kind);
    int32_t status = SEEN_SYNC_INVALID;
    SeenExecutorCoreSlot *core = lease ? seen_executor_core_slot(lease->core) : NULL;
    if (core) {
        status = SEEN_SYNC_LIMIT;
        if (atomic_load_explicit(&core->strong, memory_order_relaxed) < SEEN_EXECUTOR_MAX_CORE_REFS) {
            status = seen_executor_core_bind_locked(lease->core, new_wrapper, out_bound);
            if (status == SEEN_SYNC_OK) {
                atomic_fetch_add_explicit(&core->strong, 1, memory_order_relaxed);
                *out_payload = core->payload;
            }
        }
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return status;
}
int64_t seen_executor_sync_view(uint64_t bound, int64_t wrapper, int64_t payload,
    int32_t kind, uint64_t guard_bound, int64_t guard_wrapper, int64_t guard_payload) {
    if (pthread_mutex_lock(&seen_executor_core_registry)) abort();
    SeenExecutorCoreLeaseSlot *lease = seen_executor_sync_bound(bound, wrapper, payload, kind);
    SeenExecutorCoreLeaseSlot *guard = seen_executor_core_bound_slot(guard_bound, guard_wrapper, guard_payload);
    int valid = lease && guard && !seen_executor_sync_coreless(kind) &&
        lease->core == guard->core && guard->guard_held == 1 &&
        pthread_equal(guard->guard_thread, pthread_self());
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (!valid) abort();
    return payload;
}
int64_t seen_executor_sync_atomic_view(uint64_t bound, int64_t wrapper, int64_t payload) {
    if (pthread_mutex_lock(&seen_executor_core_registry)) abort();
    int valid = seen_executor_sync_bound(bound, wrapper, payload, SEEN_EXECUTOR_SYNC_ATOMIC) != NULL;
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (!valid) abort();
    return payload;
}
int64_t seen_executor_sync_value_view(uint64_t bound, int64_t wrapper, int64_t payload,
    int32_t kind) {
    if (!seen_executor_sync_coreless(kind) || pthread_mutex_lock(&seen_executor_core_registry)) abort();
    int valid = seen_executor_sync_bound(bound, wrapper, payload, kind) != NULL;
    pthread_mutex_unlock(&seen_executor_core_registry);
    if (!valid) abort();
    return payload;
}
int64_t seen_executor_sync_strong_count(int64_t wrapper, int32_t kind) {
    if (!wrapper) return -1;
    if (pthread_mutex_lock(&seen_executor_core_registry)) return -1;
    uint32_t binding = seen_executor_binding_index(wrapper);
    int64_t result = -1;
    if (binding != SEEN_EXECUTOR_LEASE_BINDINGS && seen_executor_lease_bindings[binding].wrapper) {
        SeenExecutorCoreLeaseSlot *lease = &seen_executor_core_leases[seen_executor_lease_bindings[binding].slot];
        SeenExecutorSyncSlot *slot = seen_executor_sync_slot(lease->sync);
        if (slot && slot->kind == kind && lease->wrapper == wrapper)
            result = (int64_t)atomic_load_explicit(&slot->strong, memory_order_relaxed);
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return result;
}
int32_t seen_executor_sync_is_live(int64_t wrapper, int32_t kind) {
    if (!wrapper) return -1;
    if (pthread_mutex_lock(&seen_executor_core_registry)) return -1;
    uint32_t binding = seen_executor_binding_index(wrapper);
    int32_t result = 0;
    if (binding == SEEN_EXECUTOR_LEASE_BINDINGS) result = -1;
    else if (seen_executor_lease_bindings[binding].wrapper) {
        SeenExecutorCoreLeaseSlot *lease = &seen_executor_core_leases[seen_executor_lease_bindings[binding].slot];
        SeenExecutorSyncSlot *slot = seen_executor_sync_slot(lease->sync);
        result = slot && slot->kind == kind && lease->wrapper == wrapper ? 1 : -1;
    }
    pthread_mutex_unlock(&seen_executor_core_registry);
    return result;
}
uint64_t seen_executor_live_sync_states(void) {
    return atomic_load_explicit(&seen_executor_sync_count, memory_order_relaxed);
}

uint64_t seen_executor_current_owner(void) { return seen_executor_owner; }
int64_t seen_executor_current_task(void) { return seen_executor_task; }
int64_t seen_executor_swap_task(int64_t task) {
    int64_t previous = seen_executor_task;
    seen_executor_task = task;
    return previous;
}
uint64_t seen_executor_live_threads(void) {
    return atomic_load_explicit(&seen_executor_thread_count,
                                memory_order_relaxed);
}

#else
int32_t seen_executor_validate_placement(int32_t cpu, int32_t node) {
    if (cpu < -1 || node < -1) return SEEN_SYNC_INVALID;
    return cpu == -1 && node == -1 ? SEEN_SYNC_OK : SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_apply_placement(int32_t cpu, int32_t node) {
    return seen_executor_validate_placement(cpu, node);
}
int32_t seen_executor_thread_create(int64_t entry, int64_t argument,
    uint64_t stack_bytes, uint64_t *out_handle) {
    (void)entry; (void)argument; (void)stack_bytes; (void)out_handle;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_thread_join(uint64_t *handle) {
    if (handle && *handle == 0) return SEEN_SYNC_OK;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_register(int64_t payload, int64_t cleanup,
    uint64_t *out_lease) {
    (void)payload; (void)cleanup; (void)out_lease; return SEEN_SYNC_UNSUPPORTED;
}
static _Thread_local int64_t seen_executor_unsupported_finalizing;
int32_t seen_executor_core_finish_cleanup(int64_t payload) {
    if (!payload || seen_executor_unsupported_finalizing != payload)
        return SEEN_SYNC_INVALID;
    seen_executor_unsupported_finalizing = 0;
    return SEEN_SYNC_OK;
}
int32_t seen_executor_core_adopt(int64_t payload, int64_t cleanup,
    uint64_t *out_lease) {
    if (!payload || !cleanup || !out_lease || *out_lease) abort();
    int64_t previous = seen_executor_unsupported_finalizing;
    seen_executor_unsupported_finalizing = payload;
    ((SeenExecutorCoreCleanup)(uintptr_t)cleanup)(payload);
    seen_executor_unsupported_finalizing = previous;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_retain(uint64_t lease, uint64_t *out_lease) {
    (void)lease; (void)out_lease; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_release(uint64_t *lease) {
    if (lease && !*lease) return SEEN_SYNC_OK;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_view(uint64_t lease, int64_t *out_payload) {
    (void)lease; (void)out_payload; return SEEN_SYNC_UNSUPPORTED;
}
uint64_t seen_executor_live_cores(void) { return 0; }
int32_t seen_executor_thread_create_leased(int64_t entry, uint64_t lease,
    uint64_t stack_bytes, uint64_t *out_handle) {
    (void)entry; (void)lease; (void)stack_bytes; (void)out_handle;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_bind(uint64_t *lease, int64_t wrapper,
    int64_t payload, uint64_t *out_bound) {
    (void)lease; (void)wrapper; (void)payload; (void)out_bound;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_clone_bound(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t new_wrapper, uint64_t *out_bound) {
    (void)bound; (void)wrapper; (void)payload; (void)new_wrapper; (void)out_bound;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_validate_bound(uint64_t bound, int64_t wrapper,
    int64_t payload) {
    (void)bound; (void)wrapper; (void)payload; return SEEN_SYNC_UNSUPPORTED;
}
int64_t seen_executor_core_view_bound(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    (void)wrapper; (void)bound; (void)payload; abort();
}
int32_t seen_executor_core_release_bound(uint64_t *bound, int64_t wrapper,
    int64_t payload) {
    (void)wrapper; (void)payload;
    if (bound && !*bound) return SEEN_SYNC_OK;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_join_bind(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t join, int64_t slot, int64_t id, int64_t target) {
    (void)bound; (void)wrapper; (void)payload; (void)join; (void)slot;
    (void)id; (void)target; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_join_clone(int64_t join, int64_t new_wrapper,
    uint64_t *out_bound, int64_t *out_payload, int64_t *out_slot,
    int64_t *out_id, int64_t *out_target) {
    (void)join; (void)new_wrapper; (void)out_bound; (void)out_payload;
    (void)out_slot; (void)out_id; (void)out_target; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_join_take(int64_t join, int64_t new_wrapper,
    uint64_t *out_bound, int64_t *out_payload, int64_t *out_slot,
    int64_t *out_id, int64_t *out_target) {
    (void)join; (void)new_wrapper; (void)out_bound; (void)out_payload;
    (void)out_slot; (void)out_id; (void)out_target; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_join_finish(int64_t join, int64_t slot, int64_t id,
    int64_t target) {
    (void)join; (void)slot; (void)id; (void)target; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_join_release(int64_t join) {
    (void)join; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_set_mutex(uint64_t bound, int64_t wrapper,
    int64_t payload, uint64_t mutex) {
    (void)bound; (void)wrapper; (void)payload; (void)mutex;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_set_condition(uint64_t bound, int64_t wrapper,
    int64_t payload, uint64_t condition) {
    (void)bound; (void)wrapper; (void)payload; (void)condition;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_guard_notify(int64_t guard, uint64_t bound,
    int64_t payload) {
    (void)guard; (void)bound; (void)payload; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_guard_wait(int64_t guard, uint64_t bound,
    int64_t payload, int64_t deadline) {
    (void)guard; (void)bound; (void)payload; (void)deadline;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_guard_acquire(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t guard, int64_t deadline, uint64_t *out_bound) {
    (void)bound; (void)wrapper; (void)payload; (void)guard; (void)deadline;
    (void)out_bound; return SEEN_SYNC_UNSUPPORTED;
}
int64_t seen_executor_core_guard_view(int64_t guard, uint64_t bound,
    int64_t payload) { (void)guard; (void)bound; (void)payload; abort(); }
int32_t seen_executor_core_guard_release(uint64_t *bound, int64_t guard,
    int64_t payload) {
    (void)guard; (void)payload;
    if (bound && !*bound) return SEEN_SYNC_OK;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_lease_lock(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline) {
    (void)wrapper; (void)bound; (void)payload; (void)deadline;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_lease_lock_required(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline) {
    (void)wrapper; (void)bound; (void)payload; (void)deadline;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_lease_unlock(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    (void)wrapper; (void)bound; (void)payload; return SEEN_SYNC_UNSUPPORTED;
}
int64_t seen_executor_core_lease_locked_view(int64_t wrapper, uint64_t bound,
    int64_t payload) { (void)wrapper; (void)bound; (void)payload; abort(); }
int32_t seen_executor_core_lease_wait(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline) {
    (void)wrapper; (void)bound; (void)payload; (void)deadline;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_lease_notify(int64_t wrapper, uint64_t bound,
    int64_t payload) {
    (void)wrapper; (void)bound; (void)payload; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_thread_create_bound(int64_t entry, int64_t wrapper,
    uint64_t bound, int64_t payload, uint64_t stack_bytes, uint64_t *out_handle) {
    (void)entry; (void)wrapper; (void)bound; (void)payload; (void)stack_bytes;
    (void)out_handle; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_core_bind_worker(int64_t wrapper, int64_t payload,
    uint64_t *out_bound) { (void)wrapper; (void)payload; (void)out_bound;
    return SEEN_SYNC_UNSUPPORTED; }
int32_t seen_executor_context_enter(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t context, int64_t operation, int64_t ticket,
    int64_t slot, int64_t id, int64_t depth) {
    (void)wrapper; (void)bound; (void)payload; (void)context; (void)operation;
    (void)ticket; (void)slot; (void)id; (void)depth; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_context_leave(int64_t context) {
    (void)context; return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_context_current(int64_t context, int64_t payload,
    int64_t slot, int64_t id, int64_t depth) {
    (void)context; (void)payload; (void)slot; (void)id; (void)depth; return 0;
}
int64_t seen_executor_context_operation(int64_t context) { (void)context; abort(); }
int64_t seen_executor_context_ticket(int64_t wrapper, uint64_t bound,
    int64_t payload) { (void)wrapper; (void)bound; (void)payload; abort(); }
uint64_t seen_executor_live_core_leases(void) { return 0; }
static _Thread_local int64_t seen_executor_sync_unsupported_finalizing;
int32_t seen_executor_sync_adopt(int64_t payload, int64_t cleanup, int32_t kind,
    uint64_t core_bound, int64_t core_wrapper, int64_t core_payload,
    int64_t wrapper, uint64_t *out_bound) {
    (void)kind; (void)core_bound; (void)core_wrapper; (void)core_payload;
    if (!payload || !cleanup || !wrapper || !out_bound || *out_bound) abort();
    int64_t previous = seen_executor_sync_unsupported_finalizing;
    seen_executor_sync_unsupported_finalizing = payload;
    ((SeenExecutorCoreCleanup)(uintptr_t)cleanup)(payload);
    if (seen_executor_sync_unsupported_finalizing != 0) abort();
    seen_executor_sync_unsupported_finalizing = previous;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_sync_finish_cleanup(int64_t payload) {
    if (!payload || seen_executor_sync_unsupported_finalizing != payload) return SEEN_SYNC_INVALID;
    seen_executor_sync_unsupported_finalizing = 0; return SEEN_SYNC_OK;
}
int32_t seen_executor_sync_clone(uint64_t bound, int64_t wrapper, int64_t payload,
    int32_t kind, int64_t new_wrapper, uint64_t *out_bound) {
    (void)bound; (void)wrapper; (void)payload; (void)kind; (void)new_wrapper; (void)out_bound;
    return SEEN_SYNC_UNSUPPORTED;
}
int32_t seen_executor_sync_release(int64_t wrapper, int32_t kind) {
    (void)wrapper; (void)kind; return SEEN_SYNC_OK;
}
int32_t seen_executor_sync_core_clone(uint64_t bound, int64_t wrapper,
    int64_t payload, int32_t kind, int64_t new_wrapper, uint64_t *out_bound,
    int64_t *out_payload) {
    (void)bound; (void)wrapper; (void)payload; (void)kind; (void)new_wrapper;
    (void)out_bound; (void)out_payload; return SEEN_SYNC_UNSUPPORTED;
}
int64_t seen_executor_sync_view(uint64_t bound, int64_t wrapper, int64_t payload,
    int32_t kind, uint64_t guard_bound, int64_t guard_wrapper, int64_t guard_payload) {
    (void)bound; (void)wrapper; (void)payload; (void)kind; (void)guard_bound;
    (void)guard_wrapper; (void)guard_payload; abort();
}
int64_t seen_executor_sync_atomic_view(uint64_t bound, int64_t wrapper, int64_t payload) {
    (void)bound; (void)wrapper; (void)payload; abort();
}
int64_t seen_executor_sync_value_view(uint64_t bound, int64_t wrapper, int64_t payload,
    int32_t kind) {
    (void)bound; (void)wrapper; (void)payload; (void)kind; abort();
}
int64_t seen_executor_sync_strong_count(int64_t wrapper, int32_t kind) {
    (void)wrapper; (void)kind; return -1;
}
int32_t seen_executor_sync_is_live(int64_t wrapper, int32_t kind) {
    (void)wrapper; (void)kind; return 0;
}
uint64_t seen_executor_live_sync_states(void) { return 0; }
uint64_t seen_executor_current_owner(void) { return 0; }
int64_t seen_executor_current_task(void) { return 0; }
int64_t seen_executor_swap_task(int64_t task) { (void)task; return 0; }
uint64_t seen_executor_live_threads(void) { return 0; }
#endif
