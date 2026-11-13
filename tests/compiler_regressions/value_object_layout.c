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
typedef struct { SeenString text; } TextValue;
static int destroyed;
static void text_fields(int64_t handle) {
    TextValue* value = (TextValue*)(intptr_t)handle;
    seen_str_release(value->text);
    destroyed++;
}
static void region_field_counts(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenString outside = seen_int_to_string(1234567);
    assert(seen_str_header(outside) == 1);
    void* region = seen_region_scope_enter(1024, 0);
    TextValue* value = seen_value_alloc(sizeof(TextValue), 8);
    value->text = outside;
    seen_str_retain(outside);
    seen_value_region_cleanup(value, text_fields);
    assert(seen_str_header(outside) == 2);
    seen_value_retain(value);
    assert(!seen_value_release(value));
    assert(!seen_value_release(value));
    assert(destroyed == 0 && seen_str_header(outside) == 2);
    seen_region_scope_exit(region);
    assert(destroyed == 1 && seen_str_header(outside) == 1);
    seen_str_release(outside);
    assert(seen_memory_used_bytes() == baseline);
}
int main(void) {
    seen_string_rc_enable();
    region_field_counts();
    one(8, 8); one(24, 8); one(24, 16); one(32, 16); one(64, 32); one(128, 64);
    assert(!seen_value_release(NULL));
    seen_value_retain(NULL);
    puts("PASS: immutable value reference counts preserve alignment and allocation budget");
    return 0;
}
