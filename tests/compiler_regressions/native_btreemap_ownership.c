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
    TYPE* map = BTreeMap_new##SUFFIX(); \
    for (int64_t i = 0; i < 80; ++i) { \
        KEY key = key_##K(i); VALUE value = key_##V(i); \
        assert(BTreeMap_insert##SUFFIX(map, key, value)); \
        release_##K(key); release_##V(value); \
    } \
    KEY key = key_##K(20); VALUE replacement = key_##V(120); \
    assert(!BTreeMap_insert##SUFFIX(map, key, replacement)); \
    release_##V(replacement); \
    assert(equal_##V(BTreeMap_getUnchecked##SUFFIX(map, key), 120)); \
    VALUE removed = BTreeMap_removeUnchecked##SUFFIX(map, key); \
    release_##K(key); \
    assert(map->length == 79); \
    BTreeMap_clear##SUFFIX(map); assert(map->length == 0); \
    key = key_##K(300); replacement = key_##V(400); \
    BTreeMap_insert##SUFFIX(map, key, replacement); \
    release_##K(key); release_##V(replacement); \
    BTreeMap_free##SUFFIX(map); \
    assert(equal_##V(removed, 120)); release_##V(removed); \
    assert(seen_memory_used_bytes() == before); \
}
TEST(, SeenBTreeMap, int64_t, int64_t, i64, i64)
TEST(_str, SeenBTreeMapStr, SeenString, int64_t, str, i64)
TEST(_str_str, SeenBTreeMapStrStr, SeenString, SeenString, str, str)
TEST(_int_str, SeenBTreeMapIntStr, int64_t, SeenString, i64, str)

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
    SeenBTreeMap* map = BTreeMap_new();
    BTreeMap_setDropCallbacks(map, drop_owner, drop_owner);
    int64_t key = owner(1), old = owner(2), replacement = owner(3);
    BTreeMap_insert(map, key, old);
    ((Owner*)key)->refs++; /* A second legitimate owner of the same key. */
    assert(!BTreeMap_insert(map, key, replacement));
    assert(drops == 1 && ((Owner*)key)->refs == 1);
    int64_t transferred = BTreeMap_removeUnchecked(map, key);
    assert(drops == 2 && transferred == replacement);
    BTreeMap_insert(map, owner(4), owner(5)); BTreeMap_clear(map);
    assert(drops == 4); BTreeMap_free(map); drop_owner(transferred);
    assert(drops == 5);
    SeenBTreeMapStr* strkey = BTreeMap_new_str();
    BTreeMap_setDropCallbacks(strkey, NULL, drop_owner);
    SeenString text = key_str(9);
    BTreeMap_insert_str(strkey, text, owner(6)); release_str(text);
    BTreeMap_free_str(strkey); assert(drops == 6);
    SeenBTreeMapIntStr* strval = BTreeMap_new_int_str();
    BTreeMap_setDropCallbacks(strval, drop_owner, NULL);
    text = key_str(10); BTreeMap_insert_int_str(strval, owner(7), text);
    release_str(text); BTreeMap_free_int_str(strval); assert(drops == 7);
    assert(seen_memory_used_bytes() == before);
}
static void test_string_default(void) {
    int64_t before = seen_memory_used_bytes();
    SeenBTreeMapIntStr* map = BTreeMap_new_int_str();
    SeenString fallback = key_str(77);
    SeenString result = BTreeMap_removeOrDefault_int_str(map, 1, fallback);
    assert(seen_str_header(fallback) == 2);
    BTreeMap_free_int_str(map); release_str(fallback);
    assert(equal_str(result, 77)); release_str(result);
    assert(seen_memory_used_bytes() == before);
}
static void test_regions_and_views(void) {
    int64_t before = seen_memory_used_bytes();
    SeenBTreeMapIntStr* heap = BTreeMap_new_int_str();
    SeenString text = key_str(99);
    void* region = seen_region_scope_enter(0, 0);
    SeenBTreeMapStrStr* inner = BTreeMap_new_str_str();
    BTreeMap_insert_str_str(inner, text, text);
    assert(seen_str_header(text) == 3);
    BTreeMap_free_str_str(inner); assert(seen_str_header(text) == 1);
    char* block = seen_region_scope_alloc(region, 32, 8);
    memcpy(block + 8, "borrowed-view", 14);
    seen_str_mark_view_buffer(block + 8);
    SeenString view = {13, block + 8};
    BTreeMap_insert_int_str(heap, 1, view);
    SeenString saved = BTreeMap_getUnchecked_int_str(heap, 1);
    assert(saved.data != view.data && !seen_region_owns(saved.data));
    seen_region_scope_exit(region);
    assert(memcmp(saved.data, "borrowed-view", 13) == 0);
    release_str(text); BTreeMap_free_int_str(heap);
    assert(seen_memory_used_bytes() == before);
}
int main(void) {
    seen_string_rc_enable();
    for (int i = 0; i < 100; ++i) {
        test(); test_str(); test_str_str(); test_int_str(); test_string_default();
    }
    test_owners(); test_regions_and_views();
    puts("PASS: native BTreeMap four-layout String and owner lifecycle");
}
