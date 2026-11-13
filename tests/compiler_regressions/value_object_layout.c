#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

static void one(int64_t bytes, int64_t alignment) {
    int64_t baseline = seen_memory_used_bytes();
    unsigned char* payload = seen_value_alloc(bytes, alignment);
    assert((uintptr_t)payload % (uintptr_t)alignment == 0);
    assert(((int64_t*)payload)[-1] == 1);
    memset(payload, 71, (size_t)bytes);
    seen_value_retain(payload);
    assert(((int64_t*)payload)[-1] == 2);
    assert(!seen_value_release(payload));
    assert(payload[bytes - 1] == 71);
    assert(seen_value_release(payload));
    seen_value_free(payload, bytes, alignment);
    assert(seen_memory_used_bytes() == baseline);
}
int main(void) {
    one(8, 8); one(24, 8); one(24, 16); one(32, 16); one(64, 32); one(128, 64);
    assert(!seen_value_release(NULL));
    seen_value_retain(NULL);
    puts("PASS: immutable value reference counts preserve alignment and allocation budget");
    return 0;
}
