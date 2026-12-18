/* Exercise the native owned class-handle transfer under the 0.24 (WP-7)
 * null-pointer niche: a class `C?` slot holds the handle itself, 0 for null. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

typedef struct {
    int64_t payload;
    int releases;
} ReleaseProof;

static int64_t observe_release(void *context, int64_t event, uint64_t old,
    uint64_t current, int64_t bytes, int64_t kind) {
    (void)current; (void)bytes; (void)kind;
    ReleaseProof *proof = context;
    if (event == 4) proof->releases++;
    if (event == 4 && old == (uint64_t)proof->payload) proof->releases += 1000;
    return 0;
}

static void owned_case(void) {
    int64_t baseline = seen_memory_used_bytes();
    int64_t *payload = seen_pool_alloc(sizeof(*payload));
    *payload = INT64_C(0x123456789abcdef);
    int64_t expected = (int64_t)(uintptr_t)payload;
    int64_t slot = expected;
    ReleaseProof proof = {expected, 0};
    assert(seen_allocation_observer_install(&proof,
        (uint64_t)(uintptr_t)observe_release) == 1);
    int64_t selected = seen_option_take_owned_handle(&slot);
    /* The slot is cleared, the handle moves, and nothing is released. */
    assert(slot == 0 && selected == expected && proof.releases == 0);
    assert(seen_allocation_observer_remove(&proof) == 1);
    assert(*(int64_t *)(uintptr_t)selected == INT64_C(0x123456789abcdef));
    *(int64_t *)(uintptr_t)selected = 42;
    assert(seen_memory_used_bytes() == baseline + 8);
    seen_pool_free((void *)(uintptr_t)selected, 8);
    assert(seen_memory_used_bytes() == baseline);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "null-slot")) seen_option_take_owned_handle(NULL);
    if (!strcmp(argv[1], "empty-slot")) {
        int64_t empty = 0;
        seen_option_take_owned_handle(&empty);
    }
    assert(!strcmp(argv[1], "valid"));
    for (int round = 0; round < 300; ++round) owned_case();
    puts("PASS: owned nullable class handle transfers clear only the slot");
    return 0;
}
