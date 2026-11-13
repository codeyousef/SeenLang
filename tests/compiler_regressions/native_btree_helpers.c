/* Exercise the actual ordered-map representation and complete typed entry
 * cleanup; no Seen compiler output is claimed by this native-only oracle. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

static int64_t key_drops, value_drops, entry_drops;
static void key_drop(int64_t value) { if (value) ++key_drops; }
static void value_drop(int64_t value) { if (value) ++value_drops; }
static SeenString text_value(int64_t value) {
    char buffer[32];
    int length = snprintf(buffer, sizeof(buffer), "%02lld", (long long)value);
    SeenString view = { length, buffer };
    return seen_string_clone_owned(view);
}
static int64_t word_value(int64_t value) { return value + 1; }
static bool text_matches(SeenString value, int64_t expected) {
    char buffer[32];
    int length = snprintf(buffer, sizeof(buffer), "%02lld", (long long)expected);
    return value.len == length && memcmp(value.data, buffer, (size_t)length) == 0;
}
static bool word_matches(int64_t value, int64_t expected) { return value == expected + 1; }
static void text_drop(SeenString value) { seen_str_release(value); }

#define TEST_BTREE_HELPERS(SUFFIX, MAP, ENTRY, KEY_MAKE, VALUE_MAKE, KEY_DROP, VALUE_DROP, KEY_MATCH, VALUE_MATCH, KEY_WORD, VALUE_WORD) \
static void entry_drop##SUFFIX(int64_t handle) {                                         \
    ENTRY* entry = (ENTRY*)(intptr_t)handle;                                              \
    KEY_DROP(entry->key); VALUE_DROP(entry->value);                                      \
    ++entry_drops;                                                                       \
    seen_inline_storage_free(entry, sizeof(*entry), _Alignof(ENTRY));                    \
}                                                                                       \
static void btree_round##SUFFIX(void) {                                                        \
    MAP* map = BTreeMap_new##SUFFIX();                                                   \
    BTreeMap_setDropCallbacks(map, key_drop, value_drop);                                 \
    key_drops = value_drops = entry_drops = 0;                                            \
    /* Reverse insertion exercises movement and capacity growth. */                     \
    for (int64_t i = 19; i >= 0; --i) {                                                  \
        ENTRY* entry = seen_inline_storage_alloc(sizeof(*entry), _Alignof(ENTRY));       \
        entry->key = KEY_MAKE(i); entry->value = VALUE_MAKE(i + 40);                      \
        seen_btree_native_insertEntryAt##SUFFIX(map, 0, entry->key, entry->value);         \
        if (KEY_WORD) memset(&entry->key, 0, sizeof(entry->key));                         \
        if (VALUE_WORD) memset(&entry->value, 0, sizeof(entry->value));                   \
        entry_drop##SUFFIX((int64_t)(intptr_t)entry);                                    \
    }                                                                                   \
    assert(map->length == 20 && entry_drops == 20);                                      \
    assert(key_drops == 0 && value_drops == 0);                                          \
    for (int64_t i = 0; i < 20; ++i) {                                                  \
        assert(KEY_MATCH(map->entries[i].key, i));                                       \
        assert(VALUE_MATCH(map->entries[i].value, i + 40));                               \
        assert(seen_btree_native_findIndex##SUFFIX(map, map->entries[i].key) == i);       \
    }                                                                                   \
    assert(seen_btree_native_compareKeys##SUFFIX(map, map->entries[0].key,                \
        map->entries[19].key) == 0);                                                     \
    assert(seen_btree_native_compareKeys##SUFFIX(map, map->entries[0].key,                \
        map->entries[0].key) == 1);                                                      \
    assert(seen_btree_native_compareKeys##SUFFIX(map, map->entries[19].key,               \
        map->entries[0].key) == 2);                                                      \
    ENTRY* taken = seen_inline_storage_alloc(sizeof(*taken), _Alignof(ENTRY));           \
    seen_btree_native_removeEntryAt##SUFFIX(map, 9, taken);                               \
    assert(map->length == 19 && KEY_MATCH(taken->key, 9));                                \
    assert(VALUE_MATCH(taken->value, 49));                                               \
    assert(key_drops == 0 && value_drops == 0);                                          \
    assert(seen_btree_native_findIndex##SUFFIX(map, taken->key) == -10);                  \
    BTreeMap_free##SUFFIX(map);                                                          \
    assert(KEY_MATCH(taken->key, 9) && VALUE_MATCH(taken->value, 49));                    \
    entry_drop##SUFFIX((int64_t)(intptr_t)taken);                                        \
    assert(entry_drops == 21);                                                           \
}
TEST_BTREE_HELPERS(, SeenBTreeMap, BTreeMapEntry, word_value, word_value,
    key_drop, value_drop, word_matches, word_matches, 1, 1)
TEST_BTREE_HELPERS(_str, SeenBTreeMapStr, BTreeEntryStr, text_value, word_value,
    text_drop, value_drop, text_matches, word_matches, 0, 1)
TEST_BTREE_HELPERS(_str_str, SeenBTreeMapStrStr, BTreeEntryStrStr, text_value, text_value,
    text_drop, text_drop, text_matches, text_matches, 0, 0)
TEST_BTREE_HELPERS(_int_str, SeenBTreeMapIntStr, BTreeEntryIntStr, word_value, text_value,
    key_drop, text_drop, word_matches, text_matches, 1, 0)
#undef TEST_BTREE_HELPERS

int main(int argc, char** argv) {
    seen_string_rc_mode = 1;
    assert(seen_string_rc_active());
    if (argc > 1) {
        SeenBTreeMap* map = BTreeMap_new();
        BTreeMap_insert(map, 10, 20);
        BTreeMapEntry* entry = seen_inline_storage_alloc(sizeof(*entry), _Alignof(BTreeMapEntry));
        *entry = (BTreeMapEntry){ 5, 30 };
        if (!strcmp(argv[1], "remove")) seen_btree_native_removeEntryAt(map, 1, entry);
        if (!strcmp(argv[1], "position")) seen_btree_native_insertEntryAt(map, 1, entry->key, entry->value);
        if (!strcmp(argv[1], "duplicate")) {
            entry->key = 10;
            seen_btree_native_insertEntryAt(map, 0, entry->key, entry->value);
        }
        abort(); /* The invalid operation must already have trapped. */
    }
    assert(seen_btree_native_compareKeys(NULL, 2, 10) == 0);
    assert(seen_btree_native_compareKeys(NULL, INT64_MIN, INT64_MAX) == 0);
    assert(seen_btree_native_insertionIndex(NULL, INT64_MIN) == INT64_MAX);
    assert(seen_btree_native_insertionIndex(NULL, -1) == 0);
    assert(seen_btree_native_insertionIndex(NULL, -10) == 9);
    assert(seen_btree_native_insertionIndex(NULL, 9) == 9);
    btree_round(); btree_round_str(); btree_round_str_str(); btree_round_int_str();
    int64_t baseline = seen_memory_used_bytes();
    for (int i = 0; i < 100; ++i) {
        btree_round(); assert(key_drops == 20 && value_drops == 20);
        btree_round_str(); assert(key_drops == 0 && value_drops == 20);
        btree_round_str_str(); assert(key_drops == 0 && value_drops == 0);
        btree_round_int_str(); assert(key_drops == 20 && value_drops == 0);
        assert(seen_memory_used_bytes() == baseline);
    }
    puts("PASS: native BTreeMap sorted helper and complete entry ownership contracts");
    return 0;
}
