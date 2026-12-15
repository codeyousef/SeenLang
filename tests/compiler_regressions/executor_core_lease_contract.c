#define _POSIX_C_SOURCE 200809L
#include "seen_runtime.h"
#include "seen_link.h"
#include "src/executor_abi.h"
#include "sync_abi.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

void *seen_pool_alloc(int64_t);
void seen_pool_free(void *, int64_t);
static _Atomic int fail_create;
int __real_pthread_create(pthread_t *, const pthread_attr_t *,
                         void *(*)(void *), void *);
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
                         void *(*entry)(void *), void *argument) {
    if (atomic_load(&fail_create)) return EAGAIN;
    return __real_pthread_create(thread, attributes, entry, argument);
}

typedef struct CoreProbe {
    _Atomic int cancelled;
    _Atomic int completed;
    int expected_join;
} CoreProbe;
static _Atomic int cleanups;
static _Atomic int thread_cleanups;
static int alias_cleanup_fd = -1;
static void forbidden_alias_cleanup(int64_t payload) {
    (void)payload;
    const char marker = 'x';
    assert(write(alias_cleanup_fd, &marker, 1) == 1);
}
static void reject_alias_adoption(int64_t payload) {
    int channel[2];
    assert(pipe(channel) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(channel[0]);
        alias_cleanup_fd = channel[1];
        uint64_t rejected = 0;
        (void)seen_executor_core_adopt(payload,
            (int64_t)(uintptr_t)forbidden_alias_cleanup, &rejected);
        _exit(99);
    }
    close(channel[1]);
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    char marker;
    assert(read(channel[0], &marker, 1) == 0); /* never cleaned aliased owner */
    close(channel[0]);
}
static void cleanup_core(int64_t payload) {
    CoreProbe *probe = (CoreProbe *)(uintptr_t)payload;
    assert(atomic_load(&probe->completed));
    if (probe->expected_join) assert(seen_executor_live_threads() == 0);
    atomic_fetch_add(&cleanups, 1);
    seen_pool_free(probe, sizeof(*probe));
}
static CoreProbe *new_core(void) {
    CoreProbe *probe = seen_pool_alloc(sizeof(*probe));
    assert(probe);
    atomic_init(&probe->cancelled, 0);
    atomic_init(&probe->completed, 1);
    probe->expected_join = 0;
    return probe;
}
static _Atomic int finished_cleanups;
static void *finish_wrong_thread(void *raw) {
    assert(seen_executor_core_finish_cleanup((int64_t)(uintptr_t)raw) ==
        SEEN_SYNC_INVALID);
    return NULL;
}
static void finished_cleanup(int64_t payload) {
    assert(seen_executor_core_finish_cleanup(payload) == SEEN_SYNC_OK);
    assert(seen_executor_core_finish_cleanup(payload) == SEEN_SYNC_INVALID);
    atomic_fetch_add(&finished_cleanups, 1);
    seen_pool_free((void *)(uintptr_t)payload, sizeof(CoreProbe));
}
static void reuse_during_finalizer(int64_t payload) {
    uint64_t duplicate = 0;
    assert(seen_executor_core_register(payload,
        (int64_t)(uintptr_t)finished_cleanup, &duplicate) == SEEN_SYNC_INVALID);
    assert(!duplicate); /* still live until the exact pre-header-free point */
    pthread_t thread;
    assert(pthread_create(&thread, NULL, finish_wrong_thread,
        (void *)(uintptr_t)payload) == 0);
    assert(pthread_join(thread, NULL) == 0);
    assert(seen_executor_core_finish_cleanup(payload + 1) == SEEN_SYNC_INVALID);
    assert(seen_executor_core_finish_cleanup(payload) == SEEN_SYNC_OK);
    seen_pool_free((void *)(uintptr_t)payload, sizeof(CoreProbe));
    CoreProbe *reused = new_core();
    /* The actual same-thread pool slot is reusable before the old callback
       returns. A second control must own it without freeing the old slot. */
    assert((int64_t)(uintptr_t)reused == payload);
    uint64_t replacement = 0;
    assert(seen_executor_core_register(payload,
        (int64_t)(uintptr_t)finished_cleanup, &replacement) == SEEN_SYNC_OK);
    assert(seen_executor_live_cores() == 2);
    assert(seen_executor_core_release(&replacement) == SEEN_SYNC_OK);
    assert(seen_executor_live_cores() == 1);
    /* Nested cleanup restored the already-finished outer callback frame. */
    assert(seen_executor_core_finish_cleanup(payload) == SEEN_SYNC_INVALID);
    atomic_fetch_add(&finished_cleanups, 1);
}
static void finalizer_publication_protocol(void) {
    assert(seen_executor_live_cores() == 0);
    CoreProbe *probe = new_core();
    int64_t payload = (int64_t)(uintptr_t)probe;
    assert(seen_executor_core_finish_cleanup(payload) == SEEN_SYNC_INVALID);
    uint64_t root = 0;
    assert(seen_executor_core_register(payload,
        (int64_t)(uintptr_t)reuse_during_finalizer, &root) == SEEN_SYNC_OK);
    assert(seen_executor_core_release(&root) == SEEN_SYNC_OK && !root);
    assert(atomic_load(&finished_cleanups) == 2);
    assert(seen_executor_core_finish_cleanup(payload) == SEEN_SYNC_INVALID);
    assert(seen_executor_live_cores() == 0);
    /* Consuming adoption's budget-failure callback has the same one-shot
       authority although this payload was never published in a control. */
    uint64_t held[4] = {0};
    for (int i = 0; i < 4; ++i) {
        CoreProbe *item = new_core();
        assert(seen_executor_core_register((int64_t)(uintptr_t)item,
            (int64_t)(uintptr_t)finished_cleanup, &held[i]) == SEEN_SYNC_OK);
    }
    uint64_t rejected = 0;
    probe = new_core();
    assert(seen_executor_core_adopt((int64_t)(uintptr_t)probe,
        (int64_t)(uintptr_t)finished_cleanup, &rejected) == SEEN_SYNC_LIMIT);
    assert(!rejected && atomic_load(&finished_cleanups) == 3);
    for (int i = 0; i < 4; ++i)
        assert(seen_executor_core_release(&held[i]) == SEEN_SYNC_OK);
    assert(atomic_load(&finished_cleanups) == 7);
    assert(seen_executor_live_cores() == 0);
}
static uint64_t register_core(CoreProbe *probe) {
    uint64_t lease = 0;
    assert(seen_executor_core_register((int64_t)(uintptr_t)probe,
        (int64_t)(uintptr_t)cleanup_core, &lease) == SEEN_SYNC_OK);
    assert(lease);
    return lease;
}
static void join_identity_protocol(void) {
    uint64_t root = 0, bound = 0, temporary = 0;
    int root_wrapper = 0, temporary_wrapper = 0, job = 0, other_job = 0;
    CoreProbe *core = new_core();
    int64_t payload = (int64_t)(uintptr_t)core;
    assert(seen_executor_core_register(payload,
        (int64_t)(uintptr_t)finished_cleanup, &root) == SEEN_SYNC_OK);
    assert(seen_executor_core_bind(&root, (int64_t)(uintptr_t)&root_wrapper,
        payload, &bound) == SEEN_SYNC_OK);
    CoreProbe *join = new_core();
    int64_t address = (int64_t)(uintptr_t)join;
    int64_t target = (int64_t)(uintptr_t)&job;
    assert(seen_executor_join_bind(bound, (int64_t)(uintptr_t)&root_wrapper,
        payload, address, 3, 41, target) == SEEN_SYNC_OK);
    assert(seen_executor_join_bind(bound, (int64_t)(uintptr_t)&root_wrapper,
        payload, address, 3, 41, target) == SEEN_SYNC_INVALID);
    assert(seen_executor_live_core_leases() == 2);
    int64_t selected_payload = 0, slot = 0, id = 0, selected_target = 0;
    assert(seen_executor_join_clone(address + 1,
        (int64_t)(uintptr_t)&temporary_wrapper, &temporary, &selected_payload,
        &slot, &id, &selected_target) == SEEN_SYNC_INVALID);
    assert(!temporary && !selected_payload && !slot && !id && !selected_target);
    assert(seen_executor_join_clone(address,
        (int64_t)(uintptr_t)&temporary_wrapper, &temporary, &selected_payload,
        &slot, &id, &selected_target) == SEEN_SYNC_OK);
    assert(selected_payload == payload && slot == 3 && id == 41 &&
        selected_target == target);
    assert(seen_executor_join_finish(address, 3, 42, target) == SEEN_SYNC_INVALID);
    assert(seen_executor_join_finish(address, 3, 41,
        (int64_t)(uintptr_t)&other_job) == SEEN_SYNC_INVALID);
    assert(seen_executor_join_finish(address, 3, 41, target) == SEEN_SYNC_OK);
    assert(seen_executor_join_finish(address, 3, 41, target) == SEEN_SYNC_INVALID);
    assert(seen_executor_core_release_bound(&bound,
        (int64_t)(uintptr_t)&root_wrapper, payload) == SEEN_SYNC_OK);
    /* Moving a separately acquired Core lease out of the original scope
       cannot keep a freed Join's transfer authority alive. Canonical drop
       releases by actual allocation identity, without trusting source fields. */
    assert(seen_executor_join_release(address) == SEEN_SYNC_OK);
    seen_pool_free(join, sizeof(*join));
    CoreProbe *wrong_type_join = new_core();
    assert((int64_t)(uintptr_t)wrong_type_join == address);
    uint64_t wrong = 0;
    selected_payload = slot = id = selected_target = 0;
    assert(seen_executor_join_clone(address,
        (int64_t)(uintptr_t)&root_wrapper, &wrong, &selected_payload,
        &slot, &id, &selected_target) == SEEN_SYNC_INVALID);
    assert(!wrong && !selected_payload && !slot && !id && !selected_target);
    assert(seen_executor_join_release(address) == SEEN_SYNC_INVALID);
    /* A genuine new factory may bind that same reused allocation afresh. */
    assert(seen_executor_join_bind(temporary,
        (int64_t)(uintptr_t)&temporary_wrapper, payload, address, 2, 42,
        (int64_t)(uintptr_t)&other_job) == SEEN_SYNC_OK);
    assert(seen_executor_join_finish(address, 3, 41, target) == SEEN_SYNC_INVALID);
    int extra_wrappers[2] = {0};
    uint64_t extras[2] = {0};
    for (int i = 0; i < 2; ++i)
        assert(seen_executor_core_clone_bound(temporary,
            (int64_t)(uintptr_t)&temporary_wrapper, payload,
            (int64_t)(uintptr_t)&extra_wrappers[i], &extras[i]) == SEEN_SYNC_OK);
    selected_payload = slot = id = selected_target = 0;
    assert(seen_executor_join_clone(address,
        (int64_t)(uintptr_t)&root_wrapper, &wrong, &selected_payload,
        &slot, &id, &selected_target) == SEEN_SYNC_LIMIT);
    assert(!wrong && !selected_payload && !slot && !id && !selected_target);
    uint64_t count = seen_executor_live_core_leases();
    /* Destruction must revoke and preserve its sole count even with every
       binding slot occupied; it transfers the record rather than retaining. */
    assert(seen_executor_join_take(address,
        (int64_t)(uintptr_t)&root_wrapper, &wrong, &selected_payload,
        &slot, &id, &selected_target) == SEEN_SYNC_OK);
    assert(seen_executor_live_core_leases() == count && selected_payload == payload &&
        slot == 2 && id == 42 && selected_target == (int64_t)(uintptr_t)&other_job);
    assert(seen_executor_join_release(address) == SEEN_SYNC_INVALID);
    seen_pool_free(wrong_type_join, sizeof(*wrong_type_join));
    for (int i = 0; i < 2; ++i)
        assert(seen_executor_core_release_bound(&extras[i],
            (int64_t)(uintptr_t)&extra_wrappers[i], payload) == SEEN_SYNC_OK);
    assert(seen_executor_core_release_bound(&wrong,
        (int64_t)(uintptr_t)&root_wrapper, payload) == SEEN_SYNC_OK);
    assert(seen_executor_live_cores() == 1);
    assert(seen_executor_core_release_bound(&temporary,
        (int64_t)(uintptr_t)&temporary_wrapper, payload) == SEEN_SYNC_OK);
    assert(seen_executor_live_core_leases() == 0);
    assert(seen_executor_live_cores() == 0);
}
static void *race_retain(void *raw) {
    uint64_t root = *(uint64_t *)raw;
    for (int i = 0; i < 1000; ++i) {
        uint64_t held = 0;
        assert(seen_executor_core_retain(root, &held) == SEEN_SYNC_OK);
        int64_t payload = 0;
        assert(seen_executor_core_view(held, &payload) == SEEN_SYNC_OK);
        assert(payload);
        assert(seen_executor_core_release(&held) == SEEN_SYNC_OK && !held);
    }
    return NULL;
}
typedef struct ContextThreadProbe { int64_t context, payload; } ContextThreadProbe;
static void *context_other_thread(void *raw) {
    ContextThreadProbe *probe = raw;
    assert(!seen_executor_context_current(probe->context, probe->payload, 2, 17, 0));
    assert(seen_executor_context_leave(probe->context) == SEEN_SYNC_INVALID);
    return NULL;
}
static int64_t worker_entry(int64_t payload) {
    CoreProbe *probe = (CoreProbe *)(uintptr_t)payload;
    assert(seen_executor_current_owner() == (uint64_t)payload);
    int wrapper = 0, context = 0, nested = 0, operation = 0, job = 0;
    uint64_t bound = 0;
    assert(seen_executor_core_bind_worker((int64_t)(uintptr_t)&wrapper,
        payload + 1, &bound) == SEEN_SYNC_INVALID && !bound);
    assert(seen_executor_core_bind_worker((int64_t)(uintptr_t)&wrapper,
        payload, &bound) == SEEN_SYNC_OK);
    assert(seen_executor_context_enter((int64_t)(uintptr_t)&wrapper, bound,
        payload, (int64_t)(uintptr_t)&context, (int64_t)(uintptr_t)&operation,
        (int64_t)(uintptr_t)&job, 2, 17, 0) == SEEN_SYNC_OK);
    assert(seen_executor_current_task() == 3 * 128);
    assert(seen_executor_context_current((int64_t)(uintptr_t)&context,
        payload, 2, 17, 0));
    assert(!seen_executor_context_current((int64_t)(uintptr_t)&nested,
        payload, 2, 17, 0));
    assert(!seen_executor_context_current((int64_t)(uintptr_t)&context,
        payload, 2, 18, 0));
    ContextThreadProbe isolated = {(int64_t)(uintptr_t)&context, payload};
    pthread_t other;
    assert(pthread_create(&other, NULL, context_other_thread, &isolated) == 0);
    assert(pthread_join(other, NULL) == 0);
    assert(seen_executor_context_operation((int64_t)(uintptr_t)&context) ==
        (int64_t)(uintptr_t)&operation);
    assert(seen_executor_context_ticket((int64_t)(uintptr_t)&wrapper, bound,
        payload) == (int64_t)(uintptr_t)&job);
    assert(seen_executor_context_enter((int64_t)(uintptr_t)&wrapper, bound,
        payload, (int64_t)(uintptr_t)&nested, (int64_t)(uintptr_t)&job,
        (int64_t)(uintptr_t)&operation, 4, 19, 1) == SEEN_SYNC_OK);
    assert(!seen_executor_context_current((int64_t)(uintptr_t)&context,
        payload, 2, 17, 0));
    assert(seen_executor_context_leave((int64_t)(uintptr_t)&context) ==
        SEEN_SYNC_INVALID); /* cannot pop another frame */
    assert(seen_executor_context_leave((int64_t)(uintptr_t)&nested) == SEEN_SYNC_OK);
    assert(seen_executor_current_task() == 3 * 128);
    assert(seen_executor_context_current((int64_t)(uintptr_t)&context,
        payload, 2, 17, 0));
    assert(seen_executor_context_operation((int64_t)(uintptr_t)&context) ==
        (int64_t)(uintptr_t)&operation);
    assert(seen_executor_context_leave((int64_t)(uintptr_t)&context) == SEEN_SYNC_OK);
    assert(!seen_executor_current_task());
    assert(!seen_executor_context_current((int64_t)(uintptr_t)&context,
        payload, 2, 17, 0));
    /* Complete the leased-worker start handshake before waiting for cancel;
       without holding the lease lock, wait returns SEEN_SYNC_INVALID. */
    assert(seen_executor_core_lease_wait((int64_t)(uintptr_t)&wrapper, bound,
        payload, 0) == SEEN_SYNC_INVALID);
    assert(seen_executor_core_release_bound(&bound,
        (int64_t)(uintptr_t)&wrapper, payload) == SEEN_SYNC_OK && !bound);
    while (!atomic_load(&probe->cancelled)) { }
    atomic_store(&probe->completed, 1);
    return 0;
}
typedef struct GuardProbe {
    uint64_t root;
    int64_t wrapper;
    int64_t payload;
    uint64_t held_guard;
    int64_t held_wrapper;
    int new_wrapper;
} GuardProbe;
static void *guard_other_thread(void *raw) {
    GuardProbe *probe = raw;
    uint64_t held = probe->held_guard;
    assert(seen_executor_core_guard_release(&held, probe->held_wrapper,
        probe->payload) == SEEN_SYNC_INVALID);
    assert(held == probe->held_guard);
    uint64_t pending = 0;
    assert(seen_executor_core_guard_acquire(probe->root, probe->wrapper,
        probe->payload, (int64_t)(uintptr_t)&probe->new_wrapper, 0,
        &pending) == SEEN_SYNC_TIMEOUT);
    assert(!pending); /* timeout releases the pending count and binding */
    return NULL;
}
static void *lease_unlock_other_thread(void *raw) {
    GuardProbe *probe = raw;
    assert(seen_executor_core_lease_unlock(probe->wrapper, probe->root,
        probe->payload) == SEEN_SYNC_INVALID);
    return NULL;
}
static void *last_release_on_thread(void *raw) {
    uint64_t *lease = raw;
    assert(seen_executor_core_release(lease) == SEEN_SYNC_OK);
    atomic_fetch_add(&thread_cleanups, 1);
    return NULL;
}
typedef struct LinkedThreadProbe {
    void *address;
    _Atomic int ready;
    _Atomic int release;
} LinkedThreadProbe;
static void *park_link_heap(void *raw) {
    LinkedThreadProbe *probe = raw;
    probe->address = seen_link_alloc(64);
    assert(probe->address && seen_link_owns_storage(probe->address));
    atomic_store(&probe->ready, 1);
    while (!atomic_load(&probe->release)) { }
    seen_link_free(probe->address); /* free on its actual owning thread */
    return NULL;
}
static void test_link_provenance(void) {
    assert(!seen_link_owns_storage(NULL));
    int ordinary_stack = 0;
    assert(!seen_link_owns_storage(&ordinary_stack));
    void *ordinary_heap = seen_pool_alloc(24);
    assert(ordinary_heap && !seen_link_owns_storage(ordinary_heap));
    seen_pool_free(ordinary_heap, 24);
    const int sizes[] = {24, 32, 131072}; /* ordinary and dedicated Link segments */
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        void *linked = seen_link_alloc(sizes[i]);
        assert(linked && seen_link_owns_storage(linked));
        assert(seen_link_owns_storage((char *)linked + sizes[i] - 1));
        uint64_t rejected = 0;
        assert(seen_executor_core_register((int64_t)(uintptr_t)linked,
            (int64_t)(uintptr_t)cleanup_core, &rejected) == SEEN_SYNC_INVALID);
        assert(!rejected);
        seen_link_free(linked);
        assert(seen_link_owns_storage(linked)); /* allocator provenance persists */
    }
    void *retired = seen_link_alloc(40);
    void *first_slot = retired;
    for (unsigned i = 0;
         i < SEEN_LINK_GENERATION_RETIRED - SEEN_LINK_GENERATION_FIRST; ++i) {
        seen_link_free(retired);
        if (i + 1 < SEEN_LINK_GENERATION_RETIRED - SEEN_LINK_GENERATION_FIRST)
            retired = seen_link_alloc(40);
    }
    assert(seen_link_owns_storage(first_slot)); /* true even after retirement */
    LinkedThreadProbe other = {NULL, 0, 0};
    pthread_t thread;
    assert(pthread_create(&thread, NULL, park_link_heap, &other) == 0);
    while (!atomic_load(&other.ready)) { }
    assert(other.address && seen_link_owns_storage(other.address));
    uint64_t rejected = 0;
    assert(seen_executor_core_register((int64_t)(uintptr_t)other.address,
        (int64_t)(uintptr_t)cleanup_core, &rejected) == SEEN_SYNC_INVALID);
    assert(!rejected);
    atomic_store(&other.release, 1);
    assert(pthread_join(thread, NULL) == 0);
    assert(seen_link_owns_storage(other.address)); /* parked heap + freed slot */
    assert(seen_executor_core_register((int64_t)(uintptr_t)other.address,
        (int64_t)(uintptr_t)cleanup_core, &rejected) == SEEN_SYNC_INVALID);
    assert(!rejected && !atomic_load(&cleanups));
}
/* Counted predicate state is independent from every Source wrapper and
 * cannot be forged by copying its public scalar token/payload fields. */
static _Atomic int sync_cleanups;
static void cleanup_sync_test_core(int64_t payload) {
    seen_pool_free((void *)(uintptr_t)payload, sizeof(CoreProbe));
}
static void cleanup_sync_state(int64_t payload) {
    assert(seen_executor_sync_finish_cleanup(payload + 1) == SEEN_SYNC_INVALID);
    assert(seen_executor_sync_finish_cleanup(payload) == SEEN_SYNC_OK);
    assert(seen_executor_sync_finish_cleanup(payload) == SEEN_SYNC_INVALID);
    seen_pool_free((void *)(uintptr_t)payload, sizeof(CoreProbe));
    atomic_fetch_add(&sync_cleanups, 1);
}
static uint64_t sync_test_adopt(int kind, uint64_t core, int64_t root,
    int64_t core_payload, int64_t wrapper) {
    CoreProbe *state = new_core(); uint64_t result = 0;
    assert(seen_executor_sync_adopt((int64_t)(uintptr_t)state,
        (int64_t)(uintptr_t)cleanup_sync_state, kind, core, root, core_payload,
        wrapper, &result) == SEEN_SYNC_OK);
    return result;
}
static void sync_invalid_view(uint64_t state, int64_t wrapper, int64_t payload,
    int kind, uint64_t guard, int64_t guard_wrapper, int64_t core_payload) {
    pid_t child = fork(); assert(child >= 0);
    if (!child) {
        close(STDERR_FILENO);
        (void)seen_executor_sync_view(state, wrapper, payload, kind,
            guard, guard_wrapper, core_payload);
        _exit(99);
    }
    int status = 0; assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
}
static void sync_reject_adoption(int64_t payload) {
    int channel[2]; assert(pipe(channel) == 0);
    pid_t child = fork(); assert(child >= 0);
    if (!child) {
        close(channel[0]); alias_cleanup_fd = channel[1];
        int wrapper = 0; uint64_t rejected = 0;
        (void)seen_executor_sync_adopt(payload,
            (int64_t)(uintptr_t)forbidden_alias_cleanup,
            SEEN_EXECUTOR_SYNC_ATOMIC, 0, 0, 0,
            (int64_t)(uintptr_t)&wrapper, &rejected);
        _exit(99);
    }
    close(channel[1]); int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    char marker; assert(read(channel[0], &marker, 1) == 0);
    close(channel[0]);
}
typedef struct SyncRace { uint64_t token; int64_t wrapper, payload; } SyncRace;
static void *sync_clone_race(void *raw) {
    SyncRace *root = raw;
    int wrapper = 0;
    for (int i = 0; i < 300; ++i) {
        uint64_t held = 0;
        assert(seen_executor_sync_clone(root->token, root->wrapper, root->payload,
            SEEN_EXECUTOR_SYNC_ATOMIC, (int64_t)(uintptr_t)&wrapper, &held) == SEEN_SYNC_OK);
        int64_t shared = seen_executor_sync_atomic_view(held, (int64_t)(uintptr_t)&wrapper, root->payload);
        assert(shared == root->payload);
        atomic_fetch_add(&((CoreProbe *)(uintptr_t)shared)->completed, 1);
        assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrapper,
            SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    }
    return NULL;
}
static void *sync_last_owner_thread(void *raw) {
    SyncRace *root = raw;
    assert(seen_executor_sync_release(root->wrapper, SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    return NULL;
}
static int64_t sync_outer_finalizing;
static void sync_missing_finish(int64_t payload) { (void)payload; }
static void sync_inner_finish(int64_t payload) {
    assert(seen_executor_sync_finish_cleanup(sync_outer_finalizing) == SEEN_SYNC_INVALID);
    cleanup_sync_state(payload);
}
static void sync_outer_finish(int64_t payload) {
    int wrapper = 0; uint64_t bound = 0;
    sync_outer_finalizing = payload;
    CoreProbe *inner = new_core();
    assert(seen_executor_sync_adopt((int64_t)(uintptr_t)inner,
        (int64_t)(uintptr_t)sync_inner_finish, SEEN_EXECUTOR_SYNC_ATOMIC,
        0, 0, 0, (int64_t)(uintptr_t)&wrapper, &bound) == SEEN_SYNC_OK);
    assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrapper, SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    /* Child finishing must neither finish nor discard the outer TLS frame. */
    cleanup_sync_state(payload);
    sync_outer_finalizing = 0;
}
static void sync_callback_protocol(void) {
    pid_t child = fork(); assert(child >= 0);
    if (!child) {
        close(STDERR_FILENO);
        int wrapper = 0; uint64_t bound = 0;
        CoreProbe *state = new_core();
        assert(seen_executor_sync_adopt((int64_t)(uintptr_t)state,
            (int64_t)(uintptr_t)sync_missing_finish, SEEN_EXECUTOR_SYNC_ATOMIC,
            0, 0, 0, (int64_t)(uintptr_t)&wrapper, &bound) == SEEN_SYNC_OK);
        (void)seen_executor_sync_release((int64_t)(uintptr_t)&wrapper, SEEN_EXECUTOR_SYNC_ATOMIC);
        _exit(99);
    }
    int status = 0; assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    int wrapper = 0; uint64_t bound = 0;
    int before = atomic_load(&sync_cleanups);
    CoreProbe *state = new_core();
    assert(seen_executor_sync_adopt((int64_t)(uintptr_t)state,
        (int64_t)(uintptr_t)sync_outer_finish, SEEN_EXECUTOR_SYNC_ATOMIC,
        0, 0, 0, (int64_t)(uintptr_t)&wrapper, &bound) == SEEN_SYNC_OK);
    assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrapper, SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    assert(atomic_load(&sync_cleanups) == before + 2);
    assert(seen_executor_sync_finish_cleanup((int64_t)(uintptr_t)state) == SEEN_SYNC_INVALID);
    assert(seen_executor_live_sync_states() == 0);
}
static void counted_sync_state_protocol(void) {
    int before = atomic_load(&sync_cleanups);
    void *region = seen_region_scope_enter(0, 0);
    void *regional = seen_pool_alloc(sizeof(CoreProbe));
    assert(seen_region_owns(regional));
    sync_reject_adoption((int64_t)(uintptr_t)regional);
    seen_region_scope_exit(region);
    void *linked = seen_link_alloc(sizeof(CoreProbe));
    sync_reject_adoption((int64_t)(uintptr_t)linked);
    seen_link_free(linked);
    int wrappers[5] = {0};
    CoreProbe *state = new_core(); int64_t address = (int64_t)(uintptr_t)state;
    /* new_core seeds completed=1 for the separate Core teardown oracle.
     * This state instead counts exactly the updates made by its two workers. */
    atomic_store(&state->completed, 0);
    uint64_t root = 0, clone = 0, third = 0, rejected = 0;
    assert(seen_executor_sync_adopt(address, (int64_t)(uintptr_t)cleanup_sync_state,
        SEEN_EXECUTOR_SYNC_ATOMIC, 0, 0, 0,
        (int64_t)(uintptr_t)&wrappers[0], &root) == SEEN_SYNC_OK);
    sync_reject_adoption(address); /* duplicate never releases the existing owner */
    assert(seen_executor_sync_clone(root, (int64_t)(uintptr_t)&wrappers[4], address,
        SEEN_EXECUTOR_SYNC_ATOMIC, (int64_t)(uintptr_t)&wrappers[1], &clone) == SEEN_SYNC_INVALID && !clone);
    assert(seen_executor_sync_clone(root, (int64_t)(uintptr_t)&wrappers[0], address,
        SEEN_EXECUTOR_SYNC_BARRIER, (int64_t)(uintptr_t)&wrappers[1], &clone) == SEEN_SYNC_INVALID && !clone);
    assert(seen_executor_sync_clone(root, (int64_t)(uintptr_t)&wrappers[0], address,
        SEEN_EXECUTOR_SYNC_ATOMIC, (int64_t)(uintptr_t)&wrappers[1], &clone) == SEEN_SYNC_OK);
    assert(seen_executor_sync_clone(root, (int64_t)(uintptr_t)&wrappers[0], address,
        SEEN_EXECUTOR_SYNC_ATOMIC, (int64_t)(uintptr_t)&wrappers[2], &third) == SEEN_SYNC_OK);
    assert(seen_executor_sync_clone(root, (int64_t)(uintptr_t)&wrappers[0], address,
        SEEN_EXECUTOR_SYNC_ATOMIC, (int64_t)(uintptr_t)&wrappers[3], &rejected) == SEEN_SYNC_LIMIT && !rejected);
    assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrappers[0], SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    assert(seen_executor_sync_clone(root, (int64_t)(uintptr_t)&wrappers[0], address,
        SEEN_EXECUTOR_SYNC_ATOMIC, (int64_t)(uintptr_t)&wrappers[3], &rejected) == SEEN_SYNC_INVALID);
    assert(seen_executor_sync_atomic_view(clone, (int64_t)(uintptr_t)&wrappers[1], address) == address);
    assert(atomic_load(&sync_cleanups) == before);
    assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrappers[2], SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    assert(atomic_load(&state->completed) == 0); /* clones/retirement do not mutate state */
    SyncRace race = {clone, (int64_t)(uintptr_t)&wrappers[1], address};
    pthread_t workers[2];
    for (int i = 0; i < 2; ++i) assert(pthread_create(&workers[i], NULL, sync_clone_race, &race) == 0);
    for (int i = 0; i < 2; ++i) assert(pthread_join(workers[i], NULL) == 0);
    assert(atomic_load(&state->completed) == 600);
    assert(pthread_create(&workers[0], NULL, sync_last_owner_thread, &race) == 0);
    assert(pthread_join(workers[0], NULL) == 0);
    assert(atomic_load(&sync_cleanups) == before + 1);
    assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrappers[1], SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    /* Same wrapper address is reissued with a new generation. Old tokens
       cannot view/clone/retire the replacement; canonical revoke uses address. */
    uint64_t replacement = sync_test_adopt(SEEN_EXECUTOR_SYNC_ATOMIC, 0, 0, 0,
        (int64_t)(uintptr_t)&wrappers[1]);
    assert(replacement != clone);
    assert(seen_executor_sync_clone(clone, (int64_t)(uintptr_t)&wrappers[1], address,
        SEEN_EXECUTOR_SYNC_ATOMIC, (int64_t)(uintptr_t)&wrappers[0], &rejected) == SEEN_SYNC_INVALID);
    uint64_t second = sync_test_adopt(SEEN_EXECUTOR_SYNC_ATOMIC, 0, 0, 0,
        (int64_t)(uintptr_t)&wrappers[2]);
    (void)replacement; (void)second;
    CoreProbe *overflow = new_core(); rejected = 0;
    assert(seen_executor_sync_adopt((int64_t)(uintptr_t)overflow,
        (int64_t)(uintptr_t)cleanup_sync_state, SEEN_EXECUTOR_SYNC_ATOMIC, 0, 0, 0,
        (int64_t)(uintptr_t)&wrappers[3], &rejected) == SEEN_SYNC_LIMIT && !rejected);
    assert(atomic_load(&sync_cleanups) == before + 2); /* budget failure owns cleanup */
    for (int i = 1; i < 3; ++i) assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrappers[i], SEEN_EXECUTOR_SYNC_ATOMIC) == SEEN_SYNC_OK);
    assert(atomic_load(&sync_cleanups) == before + 4);
    /* A state view requires the same held Core, not just any valid token. */
    CoreProbe *core = new_core(); int64_t core_address = (int64_t)(uintptr_t)core;
    uint64_t raw = 0, bound = 0, held = 0;
    assert(seen_executor_core_register(core_address, (int64_t)(uintptr_t)cleanup_sync_test_core, &raw) == SEEN_SYNC_OK);
    assert(seen_executor_core_bind(&raw, (int64_t)(uintptr_t)&wrappers[0], core_address, &bound) == SEEN_SYNC_OK);
    uint64_t mutex = 0;
    assert(seen_sync_mutex_create(&mutex) == SEEN_SYNC_OK);
    assert(seen_executor_core_set_mutex(bound, (int64_t)(uintptr_t)&wrappers[0], core_address, mutex) == SEEN_SYNC_OK);
    state = new_core(); address = (int64_t)(uintptr_t)state; root = 0;
    assert(seen_executor_sync_adopt(address, (int64_t)(uintptr_t)cleanup_sync_state,
        SEEN_EXECUTOR_SYNC_BARRIER, bound, (int64_t)(uintptr_t)&wrappers[0], core_address,
        (int64_t)(uintptr_t)&wrappers[1], &root) == SEEN_SYNC_OK);
    int64_t selected = 0;
    assert(seen_executor_sync_core_clone(root, (int64_t)(uintptr_t)&wrappers[1], address,
        SEEN_EXECUTOR_SYNC_BARRIER, (int64_t)(uintptr_t)&wrappers[2], &held, &selected) == SEEN_SYNC_OK && selected == core_address);
    sync_invalid_view(root, (int64_t)(uintptr_t)&wrappers[1], address, SEEN_EXECUTOR_SYNC_BARRIER,
        held, (int64_t)(uintptr_t)&wrappers[2], core_address);
    CoreProbe *other_core = new_core();
    int64_t other_address = (int64_t)(uintptr_t)other_core;
    uint64_t other_raw = 0, other_bound = 0, other_mutex = 0;
    assert(seen_executor_core_register(other_address, (int64_t)(uintptr_t)cleanup_sync_test_core, &other_raw) == SEEN_SYNC_OK);
    assert(seen_executor_core_bind(&other_raw, (int64_t)(uintptr_t)&wrappers[3], other_address, &other_bound) == SEEN_SYNC_OK);
    assert(seen_sync_mutex_create(&other_mutex) == SEEN_SYNC_OK);
    assert(seen_executor_core_set_mutex(other_bound, (int64_t)(uintptr_t)&wrappers[3], other_address, other_mutex) == SEEN_SYNC_OK);
    assert(seen_executor_core_lease_lock((int64_t)(uintptr_t)&wrappers[3], other_bound, other_address, INT64_MAX) == SEEN_SYNC_OK);
    sync_invalid_view(root, (int64_t)(uintptr_t)&wrappers[1], address, SEEN_EXECUTOR_SYNC_BARRIER,
        other_bound, (int64_t)(uintptr_t)&wrappers[3], other_address);
    assert(seen_executor_core_lease_unlock((int64_t)(uintptr_t)&wrappers[3], other_bound, other_address) == SEEN_SYNC_OK);
    assert(seen_executor_core_release_bound(&other_bound, (int64_t)(uintptr_t)&wrappers[3], other_address) == SEEN_SYNC_OK);
    assert(seen_sync_mutex_destroy(&other_mutex) == SEEN_SYNC_OK);
    assert(seen_executor_core_lease_lock((int64_t)(uintptr_t)&wrappers[2], held, core_address, INT64_MAX) == SEEN_SYNC_OK);
    assert(seen_executor_sync_view(root, (int64_t)(uintptr_t)&wrappers[1], address,
        SEEN_EXECUTOR_SYNC_BARRIER, held, (int64_t)(uintptr_t)&wrappers[2], core_address) == address);
    sync_invalid_view(root, (int64_t)(uintptr_t)&wrappers[1], address, SEEN_EXECUTOR_SYNC_WAIT_GROUP,
        held, (int64_t)(uintptr_t)&wrappers[2], core_address);
    assert(seen_executor_core_lease_unlock((int64_t)(uintptr_t)&wrappers[2], held, core_address) == SEEN_SYNC_OK);
    assert(seen_executor_core_release_bound(&held, (int64_t)(uintptr_t)&wrappers[2], core_address) == SEEN_SYNC_OK);
    assert(seen_executor_sync_release((int64_t)(uintptr_t)&wrappers[1], SEEN_EXECUTOR_SYNC_BARRIER) == SEEN_SYNC_OK);
    assert(seen_executor_core_release_bound(&bound, (int64_t)(uintptr_t)&wrappers[0], core_address) == SEEN_SYNC_OK);
    assert(seen_sync_mutex_destroy(&mutex) == SEEN_SYNC_OK);
    assert(seen_executor_live_sync_states() == 0 && seen_executor_live_core_leases() == 0);
}

int main(int argc, char **argv) {
    seen_runtime_init(argc, argv);
    seen_memory_set_limit_bytes(INT64_C(67108864));
    // Link slabs intentionally stay mapped. Warm/prove that allocator before
    // the heap-only core accounting baseline so retained slabs are explicit.
    test_link_provenance();
    sync_callback_protocol();
    counted_sync_state_protocol();
    int64_t baseline = seen_memory_used_bytes();
    assert(seen_executor_live_cores() == 0);
    /* Actual routed region storage is rejected, not a mock provenance bit. */
    void *region = seen_region_scope_enter(0, 0);
    CoreProbe *regional = new_core();
    uint64_t rejected = 0;
    assert(seen_region_owns(regional));
    assert(seen_executor_core_register((int64_t)(uintptr_t)regional,
        (int64_t)(uintptr_t)cleanup_core, &rejected) == SEEN_SYNC_INVALID);
    assert(!rejected && !atomic_load(&cleanups));
    seen_region_scope_exit(region);

    int not_worker = 0;
    uint64_t denied_worker = 0;
    assert(seen_executor_core_bind_worker((int64_t)(uintptr_t)&not_worker,
        1, &denied_worker) == SEEN_SYNC_INVALID && !denied_worker);
    CoreProbe *probe = new_core();
    uint64_t root = register_core(probe), stale = root;
    uint64_t duplicate = 0;
    assert(seen_executor_core_register((int64_t)(uintptr_t)probe,
        (int64_t)(uintptr_t)cleanup_core, &duplicate) == SEEN_SYNC_INVALID);
    reject_alias_adoption((int64_t)(uintptr_t)probe);
    /* Harness sets MAX_CORE_REFS=8: no overflow and failure preserves count. */
    uint64_t references[7] = {0};
    for (int i = 0; i < 7; ++i)
        assert(seen_executor_core_retain(root, &references[i]) == SEEN_SYNC_OK);
    assert(seen_executor_core_retain(root, &rejected) == SEEN_SYNC_LIMIT);
    uint64_t worker = 0;
    assert(seen_executor_thread_create_leased((int64_t)(uintptr_t)worker_entry,
        root, UINT64_C(1048576), &worker) == SEEN_SYNC_LIMIT);
    assert(!worker && !rejected && !atomic_load(&cleanups));
    for (int i = 0; i < 7; ++i)
        assert(seen_executor_core_release(&references[i]) == SEEN_SYNC_OK);
    pthread_t racers[4];
    for (int i = 0; i < 4; ++i)
        assert(pthread_create(&racers[i], NULL, race_retain, &root) == 0);
    for (int i = 0; i < 4; ++i) assert(pthread_join(racers[i], NULL) == 0);
    assert(!atomic_load(&cleanups));
    atomic_store(&fail_create, 1);
    assert(seen_executor_thread_create_leased((int64_t)(uintptr_t)worker_entry,
        root, UINT64_C(1048576), &worker) == SEEN_SYNC_LIMIT);
    atomic_store(&fail_create, 0);
    assert(!worker && seen_executor_live_threads() == 0);
    atomic_store(&probe->completed, 0);
    probe->expected_join = 1;
    assert(seen_executor_thread_create_leased((int64_t)(uintptr_t)worker_entry,
        root, UINT64_C(1048576), &worker) == SEEN_SYNC_OK);
    atomic_store(&probe->cancelled, 1);
    assert(seen_executor_thread_join(&worker) == SEEN_SYNC_OK && !worker);
    assert(!atomic_load(&cleanups));
    assert(seen_executor_core_release(&root) == SEEN_SYNC_OK && !root);
    assert(atomic_load(&cleanups) == 1);
    assert(seen_executor_core_retain(stale, &rejected) == SEEN_SYNC_INVALID);
    int64_t payload = 0;
    assert(seen_executor_core_view(stale, &payload) == SEEN_SYNC_INVALID);

    /* Four-slot control budget and stale generation reuse, no lost payload. */
    uint64_t slots[4];
    for (int i = 0; i < 4; ++i) slots[i] = register_core(new_core());
    probe = new_core();
    assert(seen_executor_core_register((int64_t)(uintptr_t)probe,
        (int64_t)(uintptr_t)cleanup_core, &rejected) == SEEN_SYNC_LIMIT);
    assert(!rejected);
    cleanup_core((int64_t)(uintptr_t)probe); /* caller still owns failure */
    probe = new_core();
    assert(seen_executor_core_adopt((int64_t)(uintptr_t)probe,
        (int64_t)(uintptr_t)cleanup_core, &rejected) == SEEN_SYNC_LIMIT);
    assert(!rejected); /* consuming adoption already cleaned this payload */
    for (int i = 0; i < 4; ++i)
        assert(seen_executor_core_release(&slots[i]) == SEEN_SYNC_OK);
    assert(seen_executor_live_cores() == 0);
    /* Payload allocated by the caller may be finally freed on another OS
     * thread. Counts and allocator accounting must return to exact baseline. */
    root = register_core(new_core());
    assert(root != stale);
    pthread_t finalizer;
    assert(pthread_create(&finalizer, NULL, last_release_on_thread, &root) == 0);
    assert(pthread_join(finalizer, NULL) == 0);
    assert(!root && atomic_load(&thread_cleanups) == 1);
    assert(atomic_load(&cleanups) == 8);
    /* Source wrappers have public primitive fields. Another literal copying
     * both token and payload must not dereference or release the real owner. */
    probe = new_core();
    int64_t address = (int64_t)(uintptr_t)probe;
    root = register_core(probe);
    int wrappers[5] = {0};
    uint64_t bound[4] = {0};
    void *linked_wrapper = seen_link_alloc(24);
    uint64_t refused_binding = 0;
    assert(seen_executor_core_bind(&root, (int64_t)(uintptr_t)linked_wrapper,
        address, &refused_binding) == SEEN_SYNC_INVALID);
    assert(root && !refused_binding);
    seen_link_free(linked_wrapper);
    assert(seen_executor_core_bind(&root, (int64_t)(uintptr_t)&wrappers[0],
        address, &bound[0]) == SEEN_SYNC_OK && !root);
    assert(seen_executor_core_view_bound((int64_t)(uintptr_t)&wrappers[0],
        bound[0], address) == address);
    uint64_t forged = bound[0];
    assert(seen_executor_core_validate_bound(forged,
        (int64_t)(uintptr_t)&wrappers[1], address) == SEEN_SYNC_INVALID);
    assert(seen_executor_core_release_bound(&forged,
        (int64_t)(uintptr_t)&wrappers[1], address) == SEEN_SYNC_INVALID);
    assert(forged == bound[0]);
    assert(seen_executor_core_validate_bound(bound[0],
        (int64_t)(uintptr_t)&wrappers[0], address + 8) == SEEN_SYNC_INVALID);
    uint64_t mutex = 0;
    assert(seen_sync_mutex_create(&mutex) == SEEN_SYNC_OK);
    uint64_t condition = 0;
    assert(seen_sync_condition_create(&condition) == SEEN_SYNC_OK);
    assert(seen_executor_core_set_condition(bound[0],
        (int64_t)(uintptr_t)&wrappers[0], address, condition) == SEEN_SYNC_OK);
    assert(seen_executor_core_set_mutex(bound[0],
        (int64_t)(uintptr_t)&wrappers[0], address, mutex) == SEEN_SYNC_OK);
    uint64_t guard = 0;
    int guard_wrapper = 0;
    assert(seen_executor_core_guard_acquire(bound[0],
        (int64_t)(uintptr_t)&wrappers[0], address,
        (int64_t)(uintptr_t)&guard_wrapper, INT64_MAX, &guard) == SEEN_SYNC_OK);
    assert(seen_executor_core_guard_view((int64_t)(uintptr_t)&guard_wrapper,
        guard, address) == address);
    assert(seen_executor_core_guard_notify((int64_t)(uintptr_t)&guard_wrapper,
        guard, address) == SEEN_SYNC_OK);
    assert(seen_executor_core_guard_wait((int64_t)(uintptr_t)&guard_wrapper,
        guard, address, 0) == SEEN_SYNC_TIMEOUT);
    assert(seen_executor_core_guard_view((int64_t)(uintptr_t)&guard_wrapper,
        guard, address) == address); /* wait reacquired the actual mutex */
    assert(seen_executor_core_release_bound(&guard,
        (int64_t)(uintptr_t)&guard_wrapper, address) == SEEN_SYNC_BUSY);
    assert(guard); /* ordinary release cannot discard a held mutex */
    GuardProbe guard_probe = {bound[0], (int64_t)(uintptr_t)&wrappers[0],
        address, guard, (int64_t)(uintptr_t)&guard_wrapper, 0};
    pthread_t contender;
    assert(pthread_create(&contender, NULL, guard_other_thread, &guard_probe) == 0);
    assert(pthread_join(contender, NULL) == 0);
    assert(seen_executor_core_guard_release(&guard,
        (int64_t)(uintptr_t)&guard_wrapper, address) == SEEN_SYNC_OK && !guard);
    /* The scheduler's existing lease can scope a lock without issuing a
       second wrapper/count. A wait reacquires the mutex; release stays busy. */
    uint64_t lock_leases = seen_executor_live_core_leases();
    int64_t root_wrapper = (int64_t)(uintptr_t)&wrappers[0];
    assert(seen_executor_core_lease_lock(root_wrapper, bound[0], address,
        INT64_MAX) == SEEN_SYNC_OK);
    assert(seen_executor_live_core_leases() == lock_leases);
    assert(seen_executor_core_lease_locked_view(root_wrapper, bound[0],
        address) == address);
    assert(seen_executor_core_lease_lock(root_wrapper, bound[0], address,
        0) == SEEN_SYNC_BUSY);
    assert(seen_executor_core_release_bound(&bound[0], root_wrapper,
        address) == SEEN_SYNC_BUSY && bound[0]);
    assert(seen_executor_core_lease_wait(root_wrapper, bound[0], address,
        0) == SEEN_SYNC_TIMEOUT);
    assert(seen_executor_core_lease_locked_view(root_wrapper, bound[0],
        address) == address);
    assert(seen_executor_core_lease_notify(root_wrapper, bound[0], address)
        == SEEN_SYNC_OK);
    assert(pthread_create(&contender, NULL, lease_unlock_other_thread,
        &guard_probe) == 0);
    assert(pthread_join(contender, NULL) == 0);
    assert(seen_executor_core_lease_unlock(root_wrapper, bound[0], address)
        == SEEN_SYNC_OK);
    assert(seen_executor_core_lease_unlock(root_wrapper, bound[0], address)
        == SEEN_SYNC_INVALID);
    assert(seen_executor_live_core_leases() == lock_leases);
    uint64_t bound_worker = 0;
    assert(seen_executor_thread_create_bound((int64_t)(uintptr_t)worker_entry,
        (int64_t)(uintptr_t)&wrappers[1], bound[0], address,
        UINT64_C(1048576), &bound_worker) == SEEN_SYNC_INVALID && !bound_worker);
    atomic_store(&fail_create, 1);
    assert(seen_executor_thread_create_bound((int64_t)(uintptr_t)worker_entry,
        root_wrapper, bound[0], address, UINT64_C(1048576),
        &bound_worker) == SEEN_SYNC_LIMIT && !bound_worker);
    atomic_store(&fail_create, 0);
    assert(seen_executor_live_core_leases() == lock_leases);
    atomic_store(&probe->cancelled, 1);
    atomic_store(&probe->completed, 0);
    probe->expected_join = 1;
    assert(seen_executor_thread_create_bound((int64_t)(uintptr_t)worker_entry,
        root_wrapper, bound[0], address, UINT64_C(1048576),
        &bound_worker) == SEEN_SYNC_OK);
    assert(seen_executor_thread_join(&bound_worker) == SEEN_SYNC_OK && !bound_worker);
    assert(atomic_load(&probe->completed));
    assert(seen_executor_live_core_leases() == lock_leases);
    assert(atomic_load(&cleanups) == 8);
    assert(seen_sync_condition_destroy(&condition) == SEEN_SYNC_OK && !condition);
    assert(seen_sync_mutex_destroy(&mutex) == SEEN_SYNC_OK && !mutex);
    assert(seen_executor_live_core_leases() == 1);
    int churn_wrappers[4096];
    uint64_t probes_before = seen_executor_core_test_binding_probes();
    for (int i = 0; i < 4096; ++i) {
        uint64_t temporary = 0;
        int64_t identity = (int64_t)(uintptr_t)&churn_wrappers[i];
        assert(seen_executor_core_clone_bound(bound[0],
            (int64_t)(uintptr_t)&wrappers[0], address, identity,
            &temporary) == SEEN_SYNC_OK);
        assert(seen_executor_core_release_bound(&temporary, identity,
            address) == SEEN_SYNC_OK);
    }
    /* Two simultaneously live bindings in a nine-cell test table: insert
     * and lookup each examine at most two entries. Dead history costs zero. */
    assert(seen_executor_core_test_binding_probes() - probes_before <= 4 * 4096);
    for (int i = 1; i < 4; ++i)
        assert(seen_executor_core_clone_bound(bound[0],
            (int64_t)(uintptr_t)&wrappers[0], address,
            (int64_t)(uintptr_t)&wrappers[i], &bound[i]) == SEEN_SYNC_OK);
    assert(seen_executor_live_core_leases() == 4);
    rejected = 0;
    assert(seen_executor_core_clone_bound(bound[0],
        (int64_t)(uintptr_t)&wrappers[0], address,
        (int64_t)(uintptr_t)&wrappers[4], &rejected) == SEEN_SYNC_LIMIT);
    assert(!rejected); /* no retained count on bound-record exhaustion */
    stale = bound[0];
    for (int i = 0; i < 4; ++i)
        assert(seen_executor_core_release_bound(&bound[i],
            (int64_t)(uintptr_t)&wrappers[i], address) == SEEN_SYNC_OK);
    assert(seen_executor_core_validate_bound(stale,
        (int64_t)(uintptr_t)&wrappers[0], address) == SEEN_SYNC_INVALID);
    assert(seen_executor_live_core_leases() == 0);
    assert(atomic_load(&cleanups) == 9);
    finalizer_publication_protocol();
    join_identity_protocol();
    assert(seen_executor_live_cores() == 0);
    assert(seen_memory_used_bytes() == baseline);
    puts("PASS: bounded core ownership, concurrency, rollback, join ordering, region rejection");
    return 0;
}
