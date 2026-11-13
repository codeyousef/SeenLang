/* Exercise the actual native nullable header and allocator routing. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

typedef struct {
    int64_t *slot;
    uint8_t *header;
    int64_t payload;
    int header_releases;
    int payload_releases;
} ReleaseProof;

static int64_t observe_release(void *context, int64_t event, uint64_t old,
    uint64_t current, int64_t bytes, int64_t kind) {
    (void)current; (void)kind;
    ReleaseProof *proof = context;
    if (event == 4 && old == (uint64_t)(uintptr_t)proof->header) {
        int64_t stored;
        memcpy(&stored, proof->header + 8, sizeof(stored));
        assert(bytes == 24 && *proof->slot == 0);
        assert(proof->header[0] == 0 && stored == 0);
        proof->header_releases++;
    }
    if (event == 4 && old == (uint64_t)proof->payload)
        proof->payload_releases++;
    return 0;
}

static void owned_case(int mode, int detach) {
    int64_t baseline = seen_memory_used_bytes();
    int64_t *payload = seen_pool_alloc(sizeof(*payload));
    *payload = INT64_C(0x123456789abcdef);
    /* Region headers can die before their independently owned heap payload. */
    void *region = mode == 2 ? seen_region_scope_enter(4096, 0) : NULL;
    uint8_t *header = mode == 0 ? seen_value_try_malloc(24) : seen_pool_alloc(24);
    assert(header);
    memset(header, 0xa5, 24);
    header[0] = 1;
    int64_t expected = (int64_t)(uintptr_t)payload;
    memcpy(header + 8, &expected, sizeof(expected));
    int64_t slot = (int64_t)(uintptr_t)header;
    ReleaseProof proof = {&slot, header, expected, 0, 0};
    assert(seen_allocation_observer_install(&proof,
        (uint64_t)(uintptr_t)observe_release) == 1);
    int64_t selected;
    if (detach) {
        selected = seen_option_detach_owned_handle(slot);
        int64_t remaining;
        memcpy(&remaining, header + 8, sizeof(remaining));
        assert(slot == (int64_t)(uintptr_t)header && header[0] == 0 && !remaining);
        assert(proof.header_releases == 0 && proof.payload_releases == 0);
        /* The original owner still releases its now-empty header exactly once. */
        slot = 0;
        seen_pool_free(header, 24);
    } else {
        selected = seen_option_take_owned_handle(&slot);
    }
    assert(slot == 0 && selected == expected);
    assert(proof.header_releases == (region ? 0 : 1));
    assert(proof.payload_releases == 0);
    assert(seen_allocation_observer_remove(&proof) == 1);
    if (region) seen_region_scope_exit(region);
    assert(*(int64_t *)(uintptr_t)selected == INT64_C(0x123456789abcdef));
    /* A mutation after header and region teardown proves the payload survived. */
    *(int64_t *)(uintptr_t)selected = 42;
    assert(seen_memory_used_bytes() == baseline + 8);
    assert(seen_allocation_observer_install(&proof,
        (uint64_t)(uintptr_t)observe_release) == 1);
    seen_pool_free((void *)(uintptr_t)selected, 8);
    assert(proof.payload_releases == 1);
    assert(seen_allocation_observer_remove(&proof) == 1);
    assert(seen_memory_used_bytes() == baseline);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "detach-empty")) seen_option_detach_owned_handle(0);
    if (!strncmp(argv[1], "detach-", 7)) {
        uint8_t *header = seen_pool_alloc(24);
        memset(header, 0, 24);
        header[0] = !strcmp(argv[1], "detach-none") ? 0 :
            (!strcmp(argv[1], "detach-bad-tag") ? 2 : 1);
        int64_t dummy = 123;
        if (strcmp(argv[1], "detach-null-payload")) memcpy(header + 8, &dummy, 8);
        seen_option_detach_owned_handle((int64_t)(uintptr_t)header);
    }
    if (!strcmp(argv[1], "null-slot")) seen_option_take_owned_handle(NULL);
    if (!strcmp(argv[1], "empty-slot")) {
        int64_t empty = 0;
        seen_option_take_owned_handle(&empty);
    }
    if (!strcmp(argv[1], "none") || !strcmp(argv[1], "null-payload") ||
        !strcmp(argv[1], "bad-tag")) {
        uint8_t *header = seen_pool_alloc(24);
        memset(header, 0, 24);
        header[0] = !strcmp(argv[1], "none") ? 0 :
            (!strcmp(argv[1], "bad-tag") ? 2 : 1);
        int64_t dummy = 123;
        if (strcmp(argv[1], "null-payload")) memcpy(header + 8, &dummy, 8);
        int64_t slot = (int64_t)(uintptr_t)header;
        seen_option_take_owned_handle(&slot);
    }
    assert(!strcmp(argv[1], "valid"));
    for (int round = 0; round < 100; ++round)
        for (int mode = 0; mode < 3; ++mode) {
            owned_case(mode, 0);
            owned_case(mode, 1);
        }
    puts("PASS: owned nullable handle transfers release only the header");
    return 0;
}
