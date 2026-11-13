#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

static void check_size(int64_t size) {
    SeenArray* array = seen_arr_new_with_size_ptr(size);
    unsigned char first[32], second[32], middle[32], removed[32];
    for (int64_t i = 0; i < size; i++) {
        first[i] = (unsigned char)(i + 1);
        second[i] = (unsigned char)(i + 91);
        middle[i] = (unsigned char)(i + 171);
    }
    seen_arr_insert_from(array, 0, first, size);
    seen_arr_insert_from(array, 1, second, size);
    seen_arr_insert_from(array, 1, middle, size);
    assert(array->len == 3 && array->element_size == size);
    seen_arr_remove_into(array, 1, removed, size);
    assert(array->len == 2 && memcmp(removed, middle, (size_t)size) == 0);
    assert(memcmp(array->data, first, (size_t)size) == 0);
    assert(memcmp((char*)array->data + size, second, (size_t)size) == 0);
    seen_arr_remove_into(array, 0, removed, size);
    assert(memcmp(removed, first, (size_t)size) == 0);
    assert(memcmp(array->data, second, (size_t)size) == 0);
    seen_arr_remove_into(array, 0, removed, size);
    assert(array->len == 0 && memcmp(removed, second, (size_t)size) == 0);
    seen_arr_free(array);
}

int main(void) {
    check_size(1); check_size(2); check_size(4); check_size(8);
    check_size(16); check_size(24); check_size(32);
    puts("PASS: typed array relocation preserves actual element widths");
    return 0;
}
