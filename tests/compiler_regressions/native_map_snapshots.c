/* Exercise the C ABI used by compiler-native snapshot calls. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

static int64_t snapshot_i64(int64_t value) { return value; }
static SeenString snapshot_str(int64_t value) { return seen_int_to_string(value); }
static void release_i64(int64_t value) { (void)value; }
static void release_str(SeenString value) { seen_str_release(value); }
static bool equals_i64(int64_t value, int64_t expected) { return value == expected; }
static bool equals_str(SeenString value, int64_t expected) {
    SeenString text = seen_int_to_string(expected);
    bool equal = value.len == text.len && memcmp(value.data, text.data, (size_t)text.len) == 0;
    seen_str_release(text);
    return equal;
}

#define TEST_SNAPSHOTS(FAMILY, SUFFIX, KEY, VALUE, K, V)                       \
static void test_##FAMILY##SUFFIX(void) {                                     \
    int64_t baseline = seen_memory_used_bytes();                              \
    void* map = FAMILY##_new##SUFFIX();                                      \
    SeenArray* empty = FAMILY##_keys##SUFFIX(map);                            \
    assert(empty && empty->len == 0 && empty->element_size == sizeof(KEY));   \
    seen_arr_free(empty);                                                    \
    KEY originals_k[32]; VALUE originals_v[32];                              \
    for (int64_t i = 0; i < 32; i++) {                                      \
        originals_k[i] = snapshot_##K(i);                                   \
        originals_v[i] = snapshot_##V(i + 100);                             \
        assert(FAMILY##_insert##SUFFIX(map, originals_k[i], originals_v[i])); \
    }                                                                       \
    SeenArray* keys = FAMILY##_keys##SUFFIX(map);                             \
    SeenArray* values = FAMILY##_values##SUFFIX(map);                         \
    assert(keys && values && keys->len == 32 && values->len == 32);          \
    assert(keys->cap >= 32 && values->cap >= 32);                             \
    assert(keys->element_size == sizeof(KEY));                               \
    assert(values->element_size == sizeof(VALUE));                           \
    FAMILY##_free##SUFFIX(map);                                             \
    for (int64_t i = 0; i < 32; i++) {                                      \
        release_##K(originals_k[i]); release_##V(originals_v[i]);            \
    }                                                                       \
    bool seen_k[32] = {false}, seen_v[32] = {false};                         \
    for (int64_t i = 0; i < 32; i++) {                                      \
        bool found_k = false, found_v = false;                              \
        for (int64_t j = 0; j < 32; j++) {                                  \
            if (equals_##K(((KEY*)keys->data)[i], j)) {                     \
                assert(!seen_k[j]); seen_k[j] = true; found_k = true;       \
            }                                                               \
            if (equals_##V(((VALUE*)values->data)[i], j + 100)) {           \
                assert(!seen_v[j]); seen_v[j] = true; found_v = true;       \
            }                                                               \
        }                                                                   \
        assert(found_k && found_v);                                         \
    }                                                                       \
    seen_arr_drop_range(keys, 0, NULL); seen_arr_drop_range(values, 0, NULL); \
    seen_arr_free(keys); seen_arr_free(values);                              \
    assert(seen_memory_used_bytes() == baseline);                            \
}

TEST_SNAPSHOTS(HashMap, , int64_t, int64_t, i64, i64)
TEST_SNAPSHOTS(HashMap, _str, SeenString, int64_t, str, i64)
TEST_SNAPSHOTS(HashMap, _str_str, SeenString, SeenString, str, str)
TEST_SNAPSHOTS(HashMap, _int_str, int64_t, SeenString, i64, str)
TEST_SNAPSHOTS(BTreeMap, , int64_t, int64_t, i64, i64)
TEST_SNAPSHOTS(BTreeMap, _str, SeenString, int64_t, str, i64)
TEST_SNAPSHOTS(BTreeMap, _str_str, SeenString, SeenString, str, str)
TEST_SNAPSHOTS(BTreeMap, _int_str, int64_t, SeenString, i64, str)

static void test_narrow_snapshots(void) {
    int64_t baseline = seen_memory_used_bytes();
    const int64_t widths[] = {1, 2, 4};
    for (int n = 0; n < 3; n++) {
        SeenArray* words = seen_arr_new_with_size_ptr(8);
        for (int64_t i = 0; i < 24; i++) seen_arr_push_i64(words, 0x102030400LL + i);
        SeenArray* narrow = seen_arr_repack_words(words, widths[n], 0);
        assert(narrow->len == 24 && narrow->element_size == widths[n]);
        for (int64_t i = 0; i < 24; i++) {
            uint64_t actual = 0;
            if (n == 0) actual = ((uint8_t*)narrow->data)[i];
            else if (n == 1) actual = ((uint16_t*)narrow->data)[i];
            else actual = ((uint32_t*)narrow->data)[i];
            uint64_t mask = (1ULL << (widths[n] * 8)) - 1;
            assert(actual == ((0x102030400ULL + (uint64_t)i) & mask));
        }
        seen_arr_free(narrow);
    }
    /* Actual generated Float32 insertion uses bitcast float -> i32 then
       zext i32 -> i64. Repacking must preserve those low bits exactly. */
    const uint32_t bits[] = {0x3fa00000, 0xc0200000, 0x80000000, 0x7fc01234};
    SeenArray* raw_words = seen_arr_new_with_size_ptr(8);
    for (size_t i = 0; i < sizeof(bits) / sizeof(bits[0]); ++i)
        seen_arr_push_i64(raw_words, (int64_t)bits[i]);
    SeenArray* raw_floats = seen_arr_repack_words(raw_words, 4, 0);
    assert(raw_floats->len == 4 && raw_floats->element_size == sizeof(float));
    assert(memcmp(raw_floats->data, bits, sizeof(bits)) == 0);
    seen_arr_free(raw_floats);
    SeenArray* words = seen_arr_new_with_size_ptr(8);
    for (int64_t i = 0; i < 24; i++) {
        double number = (double)i + 0.125; int64_t word;
        memcpy(&word, &number, 8); seen_arr_push_i64(words, word);
    }
    SeenArray* floats = seen_arr_repack_words(words, 4, 1);
    assert(floats->len == 24 && floats->element_size == sizeof(float));
    for (int64_t i = 0; i < 24; i++) assert(((float*)floats->data)[i] == (float)i + 0.125f);
    seen_arr_free(floats);
    assert(seen_memory_used_bytes() == baseline);
}

int main(void) {
    seen_string_rc_enable();
    test_narrow_snapshots();
    test_HashMap(); test_HashMap_str(); test_HashMap_str_str(); test_HashMap_int_str();
    test_BTreeMap(); test_BTreeMap_str(); test_BTreeMap_str_str(); test_BTreeMap_int_str();
    puts("PASS: native map snapshot Array ABI, String retention and cleanup");
    return 0;
}
