/* Exercise the actual native Vec -> Array storage and ownership boundary. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>
static SeenArray* detach_result(int64_t word, bool expected) {
    SeenResult* result = (SeenResult*)word;
    assert(result && result->isOk == expected);
    SeenArray* storage = expected ? result->okStorage : result->errStorage;
    void* payload = ((void**)storage->data)[0];
    if (!expected) {
        SeenAllocError* error = payload;
        assert(error->requestedBytes > 0);
        seen_str_release(error->message);
        seen_runtime_free_budgeted(error, sizeof(*error));
        payload = NULL;
    }
    seen_arr_free(result->okStorage); seen_arr_free(result->errStorage);
    seen_runtime_free_budgeted(result, sizeof(*result));
    return payload;
}
static void release_strings(SeenArray* array) {
    for (int64_t i = 0; i < array->len; ++i)
        seen_str_release(((SeenString*)array->data)[i]);
    seen_arr_free(array);
}
static void test_strings(void) {
    int64_t before = seen_memory_used_bytes();
    SeenVecStr* vec = Vec_new_str();
    SeenString text = seen_cstr_to_str("dynamic-string");
    Vec_push_str(vec, text); seen_str_release(text);
    SeenArray* copy = detach_result(Vec_tryToArray_str(vec), true);
    assert(copy->element_size == sizeof(SeenString));
    assert((uintptr_t)copy->data % 32 == 0);
    assert(seen_str_header(((SeenString*)copy->data)[0]) == 2);
    SeenArray* moved = Vec_drain_str(vec);
    assert(moved->len == 1 && vec->length == 0);
    assert(vec->data[0].data == NULL);
    SeenString again = seen_cstr_to_str("reused-string");
    Vec_push_str(vec, again); seen_str_release(again);
    Vec_free_str(vec);
    assert(memcmp(((SeenString*)moved->data)[0].data, "dynamic-string", 14) == 0);
    assert(seen_str_header(((SeenString*)moved->data)[0]) == 2);
    release_strings(copy); release_strings(moved);
    assert(seen_memory_used_bytes() == before);
}
static void test_nested_owners(void) {
    int64_t before = seen_memory_used_bytes();
    SeenVec* vec = Vec_new();
    SeenArray* child = seen_arr_new_str_ptr();
    SeenString text = seen_cstr_to_str("nested-owned-string");
    seen_arr_push_str(child, text); seen_str_release(text);
    Vec_push(vec, (int64_t)child);
    SeenArray* moved = Vec_drain(vec);
    assert(moved->element_size == 8 && moved->len == 1 && vec->length == 0);
    assert(vec->data[0] == 0);
    Vec_push(vec, 17); assert(Vec_pop(vec) == 17); Vec_free(vec);
    assert(((SeenArray**)moved->data)[0] == child);
    assert(memcmp(((SeenString*)child->data)[0].data, "nested-owned-string", 19) == 0);
    release_strings(child); seen_arr_free(moved);
    assert(seen_memory_used_bytes() == before);
}
static void test_scalar_layouts(void) {
    int64_t before = seen_memory_used_bytes();
    const int64_t widths[] = {1, 2, 4, 8};
    for (int n = 0; n < 4; ++n) {
        SeenVec* vec = Vec_new();
        Vec_push(vec, 0x102030405LL); Vec_push(vec, 0x60708090aLL);
        SeenArray* copy = detach_result(Vec_tryToArray_layout(vec, widths[n], 0), true);
        SeenArray* moved = Vec_drain_layout(vec, widths[n], 0);
        assert(moved->len == 2 && moved->element_size == widths[n]);
        assert(copy->element_size == widths[n] && (uintptr_t)copy->data % 32 == 0);
        for (int64_t i = 0; i < 2; ++i) {
            uint64_t expected = i == 0 ? 0x102030405ULL : 0x60708090aULL;
            uint64_t actual = 0;
            if (n == 0) actual = ((uint8_t*)moved->data)[i];
            else if (n == 1) actual = ((uint16_t*)moved->data)[i];
            else if (n == 2) actual = ((uint32_t*)moved->data)[i];
            else actual = ((uint64_t*)moved->data)[i];
            uint64_t mask = n == 3 ? UINT64_MAX : ((1ULL << (widths[n] * 8)) - 1);
            assert(actual == (expected & mask));
        }
        assert(memcmp(copy->data, moved->data, (size_t)(2 * widths[n])) == 0);
        assert(vec->length == 0); Vec_push(vec, 7); assert(Vec_get(vec, 0) == 7);
        Vec_free(vec); seen_arr_free(copy); seen_arr_free(moved);
    }
    SeenVec* floats = Vec_new();
    const uint32_t bits[] = {0x3fa00000, 0xc0200000, 0x80000000, 0x7fc01234};
    for (int i = 0; i < 4; ++i) Vec_push(floats, bits[i]);
    SeenArray* narrow = Vec_drain_layout(floats, 4, 0);
    assert(narrow->element_size == sizeof(float) && narrow->len == 4);
    assert(memcmp(narrow->data, bits, sizeof(bits)) == 0);
    Vec_free(floats); seen_arr_free(narrow);
    SeenVecFloat* wide = Vec_new_float(); Vec_push_float(wide, 1.5);
    SeenArray* doubles = Vec_drain_float(wide);
    assert(doubles->element_size == sizeof(double) && ((double*)doubles->data)[0] == 1.5);
    Vec_free_float(wide); seen_arr_free(doubles);
    assert(seen_memory_used_bytes() == before);
}
static void test_failed_snapshot(void) {
    int64_t before = seen_memory_used_bytes();
    SeenVec* vec = Vec_new();
    for (int i = 0; i < 100; ++i) Vec_push(vec, i);
    int64_t steady = seen_memory_used_bytes();
    /* Enough for the header, insufficient for the Array buffer. The error
       payload is made after restoring the budget by exercising the raw
       transaction directly, so no emergency allocator assumptions are needed. */
    seen_memory_set_limit_bytes(seen_memory_used_bytes() + seen_memory_reserved_bytes() + sizeof(SeenArray));
    int64_t requested = 0;
    SeenArray* rejected = Vec_array_copy(vec, 8, 8, 0, false, false, &requested);
    seen_memory_set_limit_bytes(0);
    assert(!rejected && requested == 800 && vec->length == 100);
    assert(seen_memory_used_bytes() == steady);
    for (int i = 0; i < 100; ++i) assert(Vec_get(vec, i) == i);
    Vec_free(vec); assert(seen_memory_used_bytes() == before);
}
static void test_regions(void) {
    int64_t before = seen_memory_used_bytes();
    SeenVecStr* values = Vec_new_str();
    SeenString text = seen_cstr_to_str("heap-count-in-region");
    Vec_push_str(values, text); seen_str_release(text);
    void* region = seen_region_scope_enter(0, 0);
    SeenArray* moved = Vec_drain_str(values);
    assert(seen_region_owns(moved));
    Vec_free_str(values);
    assert(seen_str_header(((SeenString*)moved->data)[0]) == 1);
    release_strings(moved);
    seen_region_scope_exit(region);
    assert(seen_memory_used_bytes() == before);
}
int main(void) {
    seen_string_rc_enable();
    for (int i = 0; i < 100; ++i) {
        test_strings(); test_nested_owners(); test_scalar_layouts(); test_failed_snapshot(); test_regions();
    }
    puts("PASS: native Vec drain and typed Array snapshots preserve ownership");
}
