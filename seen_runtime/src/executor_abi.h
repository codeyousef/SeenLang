#ifndef SEEN_EXECUTOR_ABI_H
#define SEEN_EXECUTOR_ABI_H

#include <stdint.h>

/* Status values match sync_abi.h. The adapter owns only OS thread lifetime;
 * the Seen executor owns its queue, task states, cancellation and shutdown. */
typedef int64_t (*SeenExecutorEntry)(int64_t argument);

int32_t seen_executor_thread_create(int64_t entry, int64_t argument,
    uint64_t stack_bytes, uint64_t *out_handle);
int32_t seen_executor_thread_join(uint64_t *handle);
/* A lease owns one strong count in a bounded, generation-checked registry.
 * Registration consumes payload only on success. Payload must be nonregional;
 * cleanup owns the complete payload and runs once, outside registry locks.
 * Each successful retain needs a distinct release; copying a token alone is
 * not retention. A view is valid only while its caller owns a strong count. */
typedef void (*SeenExecutorCoreCleanup)(int64_t payload);
int32_t seen_executor_core_register(int64_t payload, int64_t cleanup,
    uint64_t *out_lease);
/* Always consumes one actual unique payload, including normal budget failure.
 * Invalid/aliased ownership is a fatal contract violation, never cleaned twice. */
int32_t seen_executor_core_adopt(int64_t payload, int64_t cleanup,
    uint64_t *out_lease);
int32_t seen_executor_core_retain(uint64_t lease, uint64_t *out_lease);
int32_t seen_executor_core_release(uint64_t *lease);
int32_t seen_executor_core_view(uint64_t lease, int64_t *out_payload);
/* Called only by the actual last-owner/adoption-rollback cleanup, after
 * child cleanup and immediately before freeing its source allocation header.
 * One-shot, exact callback/thread/payload authority; no count/slot release. */
int32_t seen_executor_core_finish_cleanup(int64_t payload);
uint64_t seen_executor_live_cores(void);
/* Independently counted synchronization state; kinds are native authority,
 * not Source conventions. Adoption always consumes its payload. Non-atomic
 * state owns one CoreLease in that payload. View requires the matching
 * actual mutex-held Core lease/guard on the calling thread. */
enum {
    SEEN_EXECUTOR_SYNC_QUEUE = 1, SEEN_EXECUTOR_SYNC_BARRIER = 2,
    SEEN_EXECUTOR_SYNC_WAIT_GROUP = 3, SEEN_EXECUTOR_SYNC_REDUCTION = 4,
    SEEN_EXECUTOR_SYNC_ATOMIC = 5, SEEN_EXECUTOR_SYNC_ARC = 6
};
/* ATOMIC and ARC state owns no CoreLease and is reached through
 * seen_executor_sync_value_view by any live binding of its kind. */
int32_t seen_executor_sync_adopt(int64_t payload, int64_t cleanup, int32_t kind,
    uint64_t core_bound, int64_t core_wrapper, int64_t core_payload,
    int64_t wrapper, uint64_t *out_bound);
int32_t seen_executor_sync_clone(uint64_t bound, int64_t wrapper,
    int64_t payload, int32_t kind, int64_t new_wrapper, uint64_t *out_bound);
/* Idempotent revoke by actual wrapper address; mutable Source token fields
 * cannot suppress canonical destruction or release another wrapper's count. */
int32_t seen_executor_sync_release(int64_t wrapper, int32_t kind);
int32_t seen_executor_sync_core_clone(uint64_t bound, int64_t wrapper,
    int64_t payload, int32_t kind, int64_t new_wrapper, uint64_t *out_bound,
    int64_t *out_payload);
int64_t seen_executor_sync_view(uint64_t bound, int64_t wrapper, int64_t payload,
    int32_t kind, uint64_t guard_bound, int64_t guard_wrapper, int64_t guard_payload);
int64_t seen_executor_sync_atomic_view(uint64_t bound, int64_t wrapper, int64_t payload);
int64_t seen_executor_sync_value_view(uint64_t bound, int64_t wrapper, int64_t payload,
    int32_t kind);
/* Live bindings of the state behind wrapper, or -1 for a wrapper that holds no
 * binding of this kind. */
int64_t seen_executor_sync_strong_count(int64_t wrapper, int32_t kind);
/* Mandatory exactly once in the actual cleanup callback, after child cleanup
 * and immediately before freeing the payload header. Missing finish is fatal.
 * Nested cleanup restores the outer callback's exact one-shot authority. */
int32_t seen_executor_sync_finish_cleanup(int64_t payload);
int32_t seen_executor_sync_is_live(int64_t wrapper, int32_t kind);
uint64_t seen_executor_live_sync_states(void);

/* Bound Seen wrappers prevent safe literals from forging another wrapper's
 * ownership. Every operation verifies actual wrapper address and payload.
 * bind transfers one existing raw count only on success; clone acquires one.
 * These are unsafe native construction primitives, never public safe FFI. */
int32_t seen_executor_core_bind(uint64_t *lease, int64_t wrapper,
    int64_t payload, uint64_t *out_bound);
int32_t seen_executor_core_clone_bound(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t new_wrapper, uint64_t *out_bound);
int32_t seen_executor_core_validate_bound(uint64_t bound, int64_t wrapper,
    int64_t payload);
/* Foreign borrowed result is rooted in the actual wrapper argument. The
 * caller must keep that lease alive for the entire returned-view lifetime. */
int64_t seen_executor_core_view_bound(int64_t wrapper, uint64_t bound,
    int64_t payload);
int32_t seen_executor_core_release_bound(uint64_t *bound, int64_t wrapper,
    int64_t payload);
/* Internal unsafe constructor: the same closed Join<T> and target<T> must
 * come from the actual admitted task. Canonical drop must release by actual
 * wrapper address before its allocation can be reused. No permanent extra
 * task count is introduced: this is one existing bound Core lease. */
int32_t seen_executor_join_bind(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t join, int64_t slot, int64_t id, int64_t target);
int32_t seen_executor_join_clone(int64_t join, int64_t new_wrapper,
    uint64_t *out_bound, int64_t *out_payload, int64_t *out_slot,
    int64_t *out_id, int64_t *out_target);
/* Canonical destruction moves its existing count/record to a real empty
 * temporary CoreLease; no new count or binding capacity is required. */
int32_t seen_executor_join_take(int64_t join, int64_t new_wrapper,
    uint64_t *out_bound, int64_t *out_payload, int64_t *out_slot,
    int64_t *out_id, int64_t *out_target);
int32_t seen_executor_join_finish(int64_t join, int64_t slot, int64_t id,
    int64_t target);
int32_t seen_executor_join_release(int64_t join);

/* Bind the immutable synchronization handle before guarded use. This is an
 * unsafe construction primitive; it must be the actual payload's mutex. */
int32_t seen_executor_core_set_mutex(uint64_t bound, int64_t wrapper,
    int64_t payload, uint64_t mutex);
int32_t seen_executor_core_set_condition(uint64_t bound, int64_t wrapper,
    int64_t payload, uint64_t condition);
int32_t seen_executor_core_guard_notify(int64_t guard, uint64_t bound,
    int64_t payload);
int32_t seen_executor_core_guard_wait(int64_t guard, uint64_t bound,
    int64_t payload, int64_t deadline);
int32_t seen_executor_core_guard_acquire(uint64_t bound, int64_t wrapper,
    int64_t payload, int64_t guard, int64_t deadline, uint64_t *out_bound);
int64_t seen_executor_core_guard_view(int64_t guard, uint64_t bound,
    int64_t payload);
int32_t seen_executor_core_guard_release(uint64_t *bound, int64_t guard,
    int64_t payload);
/* Internal scheduler scopes reuse their existing lease record. Source must
 * end every Core view before unlock/wait and defer unlock on all exits. */
int32_t seen_executor_core_lease_lock(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline);
int32_t seen_executor_core_lease_lock_required(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline);
int32_t seen_executor_core_lease_unlock(int64_t wrapper, uint64_t bound,
    int64_t payload);
int64_t seen_executor_core_lease_locked_view(int64_t wrapper, uint64_t bound,
    int64_t payload);
int32_t seen_executor_core_lease_wait(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t deadline);
int32_t seen_executor_core_lease_notify(int64_t wrapper, uint64_t bound,
    int64_t payload);
/* A leased native worker can bind its retained core to one actual Seen
 * wrapper. A raw thread or another payload cannot manufacture that root. */
int32_t seen_executor_thread_create_bound(int64_t entry, int64_t wrapper,
    uint64_t bound, int64_t payload, uint64_t stack_bytes, uint64_t *out_handle);
int32_t seen_executor_core_bind_worker(int64_t wrapper, int64_t payload,
    uint64_t *out_bound);
/* Short callback capability. Only the exact active context may read the
 * operation; only the original execution lease may borrow the running ticket.
 * Nested helping preserves/restores the complete previous context. */
int32_t seen_executor_context_enter(int64_t wrapper, uint64_t bound,
    int64_t payload, int64_t context, int64_t operation, int64_t ticket,
    int64_t slot, int64_t id, int64_t depth);
int32_t seen_executor_context_leave(int64_t context);
int32_t seen_executor_context_current(int64_t context, int64_t payload,
    int64_t slot, int64_t id, int64_t depth);
int64_t seen_executor_context_operation(int64_t context);
int64_t seen_executor_context_ticket(int64_t wrapper, uint64_t bound,
    int64_t payload);
uint64_t seen_executor_live_core_leases(void);
#ifdef SEEN_EXECUTOR_LEASE_TEST_METRICS
uint64_t seen_executor_core_test_binding_probes(void);
#endif

/* Retains a worker count before starting; rolls back on failure and releases
 * only after entry returns. TLS owner remains the actual payload address. */
int32_t seen_executor_thread_create_leased(int64_t entry, uint64_t lease,
    uint64_t stack_bytes, uint64_t *out_handle);

uint64_t seen_executor_current_owner(void);
int64_t seen_executor_current_task(void);
int64_t seen_executor_swap_task(int64_t task);
uint64_t seen_executor_live_threads(void);
int32_t seen_executor_validate_placement(int32_t cpu, int32_t node);
int32_t seen_executor_apply_placement(int32_t cpu, int32_t node);

#endif
