#include "seen_runtime.h"
#include <stdint.h>
#include <stdio.h>

// Link allocator ABI exercised directly to certify memory accounting.
void *seen_link_alloc(int64_t size);
void seen_link_free(void *object);

// seen_memory_used_bytes counts live link objects (their slot stride, header
// included), never link slab capacity; the capacity a slab holds beyond its
// live objects is reported by seen_memory_reserved_bytes. The budget still
// charges the whole slab, so used + reserved is the charged total.
static int fail(const char *message) {
    fprintf(stderr, "FAIL: %s (used=%lld reserved=%lld)\n", message,
        (long long)seen_memory_used_bytes(),
        (long long)seen_memory_reserved_bytes());
    return 1;
}

int main(void) {
    const int64_t used0 = seen_memory_used_bytes();
    const int64_t reserved0 = seen_memory_reserved_bytes();
    // Small, mid and dedicated (large) size classes.
    static const int64_t sizes[] = {16, 64, 200, 3000, 70000, 600000};
    const int count = (int)(sizeof(sizes) / sizeof(sizes[0]));

    // Create/free cycles return used bytes to the baseline taken before the
    // first link allocation; the slabs stay as reserve.
    for (int round = 0; round < 3; round++) {
        void *objects[sizeof(sizes) / sizeof(sizes[0])];
        int64_t before = seen_memory_used_bytes();
        for (int i = 0; i < count; i++) {
            objects[i] = seen_link_alloc(sizes[i]);
            int64_t now = seen_memory_used_bytes();
            if (now - before < sizes[i] + 8) return fail("live link object not counted as used");
            if (now - before > 2 * (sizes[i] + 8) + 64) return fail("link slab capacity counted as used");
            before = now;
        }
        for (int i = 0; i < count; i++) seen_link_free(objects[i]);
        if (seen_memory_used_bytes() != used0) return fail("create/free cycle did not return to the used baseline");
        if (seen_memory_reserved_bytes() <= reserved0) return fail("link slab capacity not reported as reserved");
    }

    // A link object nobody frees is still a live allocation.
    void *leaked = seen_link_alloc(64);
    const int64_t leak_delta = seen_memory_used_bytes() - used0;
    if (leak_delta < 64 + 8 || leak_delta > 256) return fail("unfreed link object not counted as used");
    printf("leaked link object: %lld used bytes\n", (long long)leak_delta);
    seen_link_free(leaked);
    if (seen_memory_used_bytes() != used0) return fail("freeing the leaked object did not return to the baseline");

    puts("PASS: link objects are used bytes, link slab capacity is reserve");
    return 0;
}
