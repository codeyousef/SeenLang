/* Exercise the real four native layouts, not renamed source implementations. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>
static int64_t key_i64(int64_t i) { return i; }
static SeenString key_str(int64_t i) { return seen_int_to_string(i); }
static void release_i64(int64_t i) { (void)i; }
static void release_str(SeenString s) { seen_str_release(s); }
static bool equal_i64(int64_t v, int64_t i) { return v == i; }
static bool equal_str(SeenString v, int64_t i) {
    SeenString expected = key_str(i);
    bool result = seen_string_bytes_equal(v, expected);
    release_str(expected); return result;
}
#define TEST(SUFFIX, TYPE, KEY, VALUE, K, V) \
static void test##SUFFIX(void) { \
    int64_t before = seen_memory_used_bytes(); \
    TYPE* map = HashMap_new##SUFFIX(); \
    for (int64_t i = 0; i < 80; ++i) { \
        KEY key = key_##K(i); VALUE value = key_##V(i); \
        assert(HashMap_insert##SUFFIX(map, key, value)); \
        release_##K(key); release_##V(value); \
    } \
    KEY key = key_##K(20); VALUE replacement = key_##V(120); \
    assert(!HashMap_insert##SUFFIX(map, key, replacement)); \
    release_##V(replacement); \
    assert(equal_##V(HashMap_getUnchecked##SUFFIX(map, key), 120)); \
    VALUE removed = HashMap_removeUnchecked##SUFFIX(map, key); \
    release_##K(key); \
    assert(map->length == 79); \
    HashMap_clear##SUFFIX(map); assert(map->length == 0); \
    key = key_##K(300); replacement = key_##V(400); \
    HashMap_insert##SUFFIX(map, key, replacement); \
    release_##K(key); release_##V(replacement); \
    HashMap_free##SUFFIX(map); \
    assert(equal_##V(removed, 120)); release_##V(removed); \
    assert(seen_memory_used_bytes() == before); \
}
TEST(, SeenHashMap, int64_t, int64_t, i64, i64)
TEST(_str, SeenHashMapStr, SeenString, int64_t, str, i64)
TEST(_str_str, SeenHashMapStrStr, SeenString, SeenString, str, str)
TEST(_int_str, SeenHashMapIntStr, int64_t, SeenString, i64, str)

typedef struct { int refs; int id; } Owner;
static int drops;
static int64_t owner(int id) {
    Owner* p = malloc(sizeof(*p)); assert(p); p->refs = 1; p->id = id;
    return (int64_t)p;
}
static void drop_owner(int64_t word) {
    if (!word) return;
    Owner* p = (Owner*)word; assert(p->refs > 0);
    if (--p->refs == 0) { drops++; free(p); }
}
static void test_owners(void) {
    int64_t before = seen_memory_used_bytes();
    SeenHashMap* map = HashMap_new();
    HashMap_setDropCallbacks(map, drop_owner, drop_owner);
    int64_t key = owner(1), old = owner(2), replacement = owner(3);
    HashMap_insert(map, key, old);
    ((Owner*)key)->refs++; /* A second legitimate owner of the same key. */
    assert(!HashMap_insert(map, key, replacement));
    assert(drops == 1 && ((Owner*)key)->refs == 1);
    int64_t transferred = HashMap_removeUnchecked(map, key);
    assert(drops == 2 && transferred == replacement);
    HashMap_insert(map, owner(4), owner(5)); HashMap_clear(map);
    assert(drops == 4); HashMap_free(map); drop_owner(transferred);
    assert(drops == 5);
    SeenHashMapStr* strkey = HashMap_new_str();
    HashMap_setDropCallbacks(strkey, NULL, drop_owner);
    SeenString text = key_str(9);
    HashMap_insert_str(strkey, text, owner(6)); release_str(text);
    HashMap_free_str(strkey); assert(drops == 6);
    SeenHashMapIntStr* strval = HashMap_new_int_str();
    HashMap_setDropCallbacks(strval, drop_owner, NULL);
    text = key_str(10); HashMap_insert_int_str(strval, owner(7), text);
    release_str(text); HashMap_free_int_str(strval); assert(drops == 7);
    assert(seen_memory_used_bytes() == before);
}
static void test_string_default(void) {
    int64_t before = seen_memory_used_bytes();
    SeenHashMapIntStr* map = HashMap_new_int_str();
    SeenString fallback = key_str(77);
    SeenString result = HashMap_removeOrDefault_int_str(map, 1, fallback);
    assert(seen_str_header(fallback) == 2);
    HashMap_free_int_str(map); release_str(fallback);
    assert(equal_str(result, 77)); release_str(result);
    assert(seen_memory_used_bytes() == before);
}
static void test_regions_and_views(void) {
    int64_t before = seen_memory_used_bytes();
    SeenHashMapIntStr* heap = HashMap_new_int_str();
    SeenString text = key_str(99);
    void* region = seen_region_scope_enter(0, 0);
    SeenHashMapStrStr* inner = HashMap_new_str_str();
    HashMap_insert_str_str(inner, text, text);
    assert(seen_str_header(text) == 3);
    HashMap_free_str_str(inner); assert(seen_str_header(text) == 1);
    char* block = seen_region_scope_alloc(region, 32, 8);
    memcpy(block + 8, "borrowed-view", 14);
    seen_str_mark_view_buffer(block + 8);
    SeenString view = {13, block + 8};
    HashMap_insert_int_str(heap, 1, view);
    SeenString saved = HashMap_getUnchecked_int_str(heap, 1);
    assert(saved.data != view.data && !seen_region_owns(saved.data));
    seen_region_scope_exit(region);
    assert(memcmp(saved.data, "borrowed-view", 13) == 0);
    release_str(text); HashMap_free_int_str(heap);
    assert(seen_memory_used_bytes() == before);
}
static void drop_nested_map(int64_t word) { seen_pool_free((void*)word, 48); }
static void test_nested_pool_owners(void) {
    int64_t before = seen_memory_used_bytes();
    int original_drops = drops;
    for (int i = 0; i < 100; ++i) {
        SeenHashMap* outer = HashMap_new();
        SeenHashMap* inner = HashMap_new();
        HashMap_setDropCallbacks(inner, NULL, drop_owner);
        HashMap_insert(inner, 1, owner(11));
        HashMap_setDropCallbacks(outer, NULL, drop_nested_map);
        HashMap_insert(outer, 1, (int64_t)inner);
        /* Exercises the owner slab callback, including recursive release of
           another owner in the very same slab; header ABI remains 48 bytes. */
        seen_pool_free(outer, 48);
        assert(seen_memory_used_bytes() == before);
    }
    assert(drops == original_drops + 100);
}
static void test_growth_callbacks(void) {
    int64_t before = seen_memory_used_bytes();
    int original_drops = drops;
    SeenHashMap* map = HashMap_new();
    HashMap_setDropCallbacks(map, NULL, drop_owner);
    void* original_states = map->states;
    for (int64_t i = 0; i < 100; ++i) HashMap_insert(map, i, owner((int)i));
    assert(map->states != original_states && map->length == 100);
    assert(hashmap_callbacks(map)->drop_value == drop_owner);
    SeenHashMapCallbacks previous = *hashmap_callbacks(map);
    void* old_keys = map->keys; void* old_values = map->values;
    void* old_states = map->states;
    int64_t requested = 0;
    seen_memory_set_limit_bytes(seen_memory_used_bytes() + seen_memory_reserved_bytes());
    assert(!hashmap_try_resize(map, 1048576, &requested));
    seen_memory_set_limit_bytes(0);
    assert(map->keys == old_keys && map->values == old_values && map->states == old_states);
    assert(memcmp(hashmap_callbacks(map), &previous, sizeof(previous)) == 0);
    HashMap_free(map);
    assert(drops == original_drops + 100);
    assert(seen_memory_used_bytes() == before);
}
int main(void) {
    seen_string_rc_enable();
    for (int i = 0; i < 100; ++i) {
        test(); test_str(); test_str_str(); test_int_str(); test_string_default();
    }
    test_owners(); test_regions_and_views(); test_nested_pool_owners(); test_growth_callbacks();
    puts("PASS: native HashMap four-layout String and owner lifecycle");
}
