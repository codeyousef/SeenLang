/* Actual runtime layouts: frozen generic boxes and concrete inline Strings. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

static void release_case(bool boxed, bool pooled, bool regional) {
    int64_t baseline = seen_memory_used_bytes();
    void* region = regional ? seen_region_scope_enter(4096, 0) : NULL;
    SeenString value = seen_int_to_string(123456789);
    if (seen_string_rc_active()) seen_str_retain(value);
    SeenArray* ok = seen_arr_new_with_size_ptr(boxed ? sizeof(void*) : sizeof(value));
    if (boxed) {
        void* box = seen_inline_storage_alloc_owned(sizeof(value), _Alignof(SeenString));
        memcpy(box, &value, sizeof(value));
        seen_arr_push_ptr(ok, box);
    } else {
        seen_arr_insert_typed(ok, 0, &value, sizeof(value), _Alignof(SeenString));
    }
    SeenArray* err = seen_arr_new_ptr_ptr();
    SeenResult* result = pooled ? seen_pool_alloc(sizeof(*result))
        : seen_value_try_malloc(sizeof(*result));
    assert(result);
    *result = (SeenResult){true, ok, err};
    seen_result_free_string_ok_owned((int64_t)(intptr_t)result);
    if (seen_string_rc_active()) {
        /* Extraction and teardown consume exactly the transferred count. */
        assert(seen_str_header(value) == 1);
        assert(value.len == 9 && !memcmp(value.data, "123456789", 9));
        seen_str_release(value);
    }
    if (regional) seen_region_scope_exit(region);
    assert(seen_memory_used_bytes() == baseline);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    seen_string_rc_mode = atoi(argv[1]);
    for (int round = 0; round < 100; ++round) {
        for (int boxed = 0; boxed < 2; ++boxed) {
            release_case(boxed, false, false);
            release_case(boxed, true, false);
            release_case(boxed, false, true);
        }
    }
    puts("PASS: String Result consumes boxed and inline payloads exactly once");
    return 0;
}
