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

int main(void) {
    seen_string_rc_enable();
    test_HashMap(); test_HashMap_str(); test_HashMap_str_str(); test_HashMap_int_str();
    test_BTreeMap(); test_BTreeMap_str(); test_BTreeMap_str_str(); test_BTreeMap_int_str();
    puts("PASS: native map snapshot Array ABI, String retention and cleanup");
    return 0;
}
