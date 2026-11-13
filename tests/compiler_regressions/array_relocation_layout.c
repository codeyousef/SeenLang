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

typedef struct { SeenString text; int64_t tag; } InlineText;
static int inline_released;
static void release_inline_text(int64_t address) {
    InlineText* value = (InlineText*)(intptr_t)address;
    if (value->text.len) {
        assert(value->tag >= 40 && value->tag <= 42);
        ++inline_released;
    }
    seen_str_release(value->text);
}

static void check_inline_members(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(InlineText));
    SeenString external[3];
    for (int i = 0; i < 3; ++i) {
        external[i] = seen_int_to_string(12340 + i);
        InlineText entry = {external[i], 40 + i};
        seen_str_retain(entry.text);
        seen_arr_insert_from(array, i, &entry, sizeof(entry));
        assert(seen_str_header(external[i]) == 2);
    }
    seen_arr_drop_range_typed(array, 1, sizeof(InlineText), release_inline_text);
    assert(array->len == 3 && inline_released == 2);
    assert(seen_str_header(external[0]) == 2);
    assert(seen_str_header(external[1]) == 1);
    assert(seen_str_header(external[2]) == 1);
    InlineText* values = array->data;
    assert(values[0].tag == 40 && values[0].text.len == external[0].len);
    const unsigned char* cleared = (const unsigned char*)&values[1];
    for (size_t i = 0; i < 2 * sizeof(InlineText); ++i) assert(cleared[i] == 0);
    seen_arr_drop_range_typed(array, 1, sizeof(InlineText), release_inline_text);
    assert(inline_released == 2);
    seen_arr_drop_range_typed(array, -1, sizeof(InlineText), release_inline_text);
    assert(inline_released == 3 && seen_str_header(external[0]) == 1);
    seen_arr_free(array);
    for (int i = 0; i < 3; ++i) seen_str_release(external[i]);
    assert(seen_memory_used_bytes() == baseline);
}

static void check_inline_drain(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenArray* array = seen_arr_new_with_size_ptr(sizeof(InlineText));
    SeenString external = seen_int_to_string(987654);
    InlineText entry = {external, 41};
    seen_str_retain(external);
    seen_arr_insert_from(array, 0, &entry, sizeof(entry));
    InlineText moved = *(InlineText*)array->data;
    seen_arr_forget_at(array, 0);
    assert(moved.tag == 41 && moved.text.len == external.len);
    const unsigned char* slot = array->data;
    for (size_t i = 0; i < sizeof(InlineText); ++i) assert(slot[i] == 0);
    seen_arr_drop_range_typed(array, 0, sizeof(InlineText), release_inline_text);
    assert(seen_str_header(external) == 2);
    seen_str_release(moved.text);
    assert(seen_str_header(external) == 1);
    seen_arr_free(array);
    seen_str_release(external);
    assert(seen_memory_used_bytes() == baseline);
}

static void check_overaligned(int64_t alignment) {
    int64_t baseline = seen_memory_used_bytes();
    int64_t stride = alignment * 2;
    SeenArray* array = seen_arr_new_typed_ptr(stride, alignment);
    unsigned char element[512], removed[512];
    assert(stride <= (int64_t)sizeof(element));
    for (int i = 0; i < 33; ++i) {
        memset(element, i + 1, (size_t)stride);
        seen_arr_push_typed(array, element, alignment);
        assert((uintptr_t)array->data % (uintptr_t)alignment == 0);
        assert(((unsigned char*)array->data)[i * stride + stride - 1] == i + 1);
    }
    int64_t old_limit = seen_memory_limit_bytes();
    int64_t before_failure = seen_memory_used_bytes();
    void* old_data = array->data;
    int64_t old_cap = array->cap;
    seen_memory_set_limit_bytes(before_failure);
    assert(!seen_arr_try_reserve_typed(array, old_cap * 4, alignment));
    seen_memory_set_limit_bytes(old_limit);
    assert(array->data == old_data && array->cap == old_cap && array->len == 33);
    assert(seen_memory_used_bytes() == before_failure);
    seen_arr_reserve_typed(array, 100, alignment);
    assert((uintptr_t)array->data % (uintptr_t)alignment == 0);
    memset(element, 213, (size_t)stride);
    seen_arr_insert_typed(array, 7, element, stride, alignment);
    seen_arr_remove_into(array, 7, removed, stride);
    assert(memcmp(element, removed, (size_t)stride) == 0);
    for (int i = 0; i < 33; ++i)
        assert(((unsigned char*)array->data)[i * stride + stride - 1] == i + 1);
    SeenArray* clone = seen_arr_clone_typed(array, alignment, NULL);
    assert((uintptr_t)clone->data % (uintptr_t)alignment == 0);
    assert(memcmp(array->data, clone->data, (size_t)(33 * stride)) == 0);
    SeenArray* drained = seen_arr_take_typed(array, alignment);
    assert(array->len == 0 && drained->len == 33);
    assert((uintptr_t)array->data % (uintptr_t)alignment == 0);
    assert((uintptr_t)drained->data % (uintptr_t)alignment == 0);
    seen_arr_push_typed(array, element, alignment);
    seen_arr_free_typed(array, alignment);
    seen_arr_free_typed(drained, alignment);
    seen_arr_free_typed(clone, alignment);
    assert(seen_memory_used_bytes() == baseline);
    void* region = seen_region_scope_enter(4096, 0);
    array = seen_arr_new_typed_ptr(stride, alignment);
    for (int i = 0; i < 17; ++i) seen_arr_push_typed(array, element, alignment);
    assert((uintptr_t)array->data % (uintptr_t)alignment == 0);
    drained = seen_arr_take_typed(array, alignment);
    assert((uintptr_t)array->data % (uintptr_t)alignment == 0);
    assert((uintptr_t)drained->data % (uintptr_t)alignment == 0);
    seen_arr_free_typed(array, alignment);
    seen_arr_free_typed(drained, alignment);
    seen_region_scope_exit(region);
    assert(seen_memory_used_bytes() == baseline);
}

typedef struct {
    _Alignas(64) SeenString text;
    int64_t tag;
} AlignedText;
static void retain_aligned_text(int64_t address) {
    AlignedText* value = (AlignedText*)(intptr_t)address;
    seen_str_retain(value->text);
}
static void release_aligned_text(int64_t address) {
    AlignedText* value = (AlignedText*)(intptr_t)address;
    seen_str_release(value->text);
}
static void check_aligned_fill(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenString text = seen_int_to_string(8675309);
    AlignedText value = {text, 917};
    SeenArray* zero = seen_arr_new_typed_filled(sizeof(value), _Alignof(AlignedText),
        0, &value, retain_aligned_text);
    assert(zero->len == 0 && seen_str_header(text) == 1);
    seen_arr_free_typed(zero, _Alignof(AlignedText));
    SeenArray* array = seen_arr_new_typed_filled(sizeof(value), _Alignof(AlignedText),
        17, &value, retain_aligned_text);
    assert(array->len == 17 && seen_str_header(text) == 18);
    assert((uintptr_t)array->data % _Alignof(AlignedText) == 0);
    for (int i = 0; i < 17; ++i) {
        AlignedText* entry = (AlignedText*)array->data + i;
        assert(entry->tag == 917 && entry->text.data == text.data);
    }
    SeenArray* clone = seen_arr_clone_typed(array, _Alignof(AlignedText), retain_aligned_text);
    assert(seen_str_header(text) == 35);
    seen_arr_drop_range_typed(array, 0, sizeof(value), release_aligned_text);
    seen_arr_free_typed(array, _Alignof(AlignedText));
    assert(seen_str_header(text) == 18);
    seen_arr_drop_range_typed(clone, 0, sizeof(value), release_aligned_text);
    seen_arr_free_typed(clone, _Alignof(AlignedText));
    assert(seen_str_header(text) == 1);
    seen_str_release(text);
    assert(seen_memory_used_bytes() == baseline);
}

int main(void) {
    seen_string_rc_enable();
    check_aligned_fill();
    check_overaligned(64); check_overaligned(128); check_overaligned(256);
    check_inline_members();
    check_inline_drain();
    check_size(1); check_size(2); check_size(4); check_size(8);
    check_size(16); check_size(24); check_size(32);
    puts("PASS: typed array relocation preserves actual element widths");
    return 0;
}
