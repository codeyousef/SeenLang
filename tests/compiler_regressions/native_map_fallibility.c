/* Test the exact runtime implementation, including its private buffer layout,
 * so rollback can assert pointer identity as well as public map contents. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

static const char* fallibility_step = "unspecified";
static int fallibility_stage = -1;
static int64_t fallibility_limit;
static void release_result_at(int64_t handle, bool ok,
    const char* caller, int line, const char* expression) {
    SeenResult* result = (SeenResult*)handle;
    if (!result || result->isOk != ok) {
        fprintf(stderr, "Result mismatch %s:%d %s step=%s stage=%d expected=%d actual=%d used=%lld reserved=%lld limit=%lld\n",
            caller, line, expression, fallibility_step, fallibility_stage,
            (int)ok, result ? (int)result->isOk : -1,
            (long long)seen_memory_used_bytes(),
            (long long)seen_memory_reserved_bytes(),
            (long long)(fallibility_limit ? fallibility_limit : seen_memory_limit_bytes()));
    }
    assert(result && result->isOk == ok);
    SeenArray* storage = ok ? result->okStorage : result->errStorage;
    void* payload = ((void**)storage->data)[0];
    if (ok) {
        seen_pool_free(payload, 8);
    } else {
        SeenAllocError* error = (SeenAllocError*)payload;
        assert(error->requestedBytes > 0);
        seen_str_release(error->message);
        seen_runtime_free_budgeted(error, sizeof(*error));
    }
    seen_arr_free(result->okStorage);
    seen_arr_free(result->errStorage);
    seen_runtime_free_budgeted(result, sizeof(*result));
}
#define release_result(handle, ok) \
    release_result_at((handle), (ok), __func__, __LINE__, #handle)
static int64_t committed(void) {
    return seen_memory_used_bytes() + seen_memory_reserved_bytes();
}
static int64_t key_i64(int64_t i) { return i; }
static SeenString key_str(int64_t i) { return seen_int_to_string(i); }
static void lend_end_i64(int64_t value) { (void)value; }
static void lend_end_str(SeenString value) { seen_str_release(value); }
static bool value_equal_i64(int64_t value, int64_t i) { return value == i; }
static bool value_equal_str(SeenString value, int64_t i) {
    SeenString expected = seen_int_to_string(i);
    bool equal = seen_string_bytes_equal(value, expected);
    seen_str_release(expected);
    return equal;
}

#define TEST_LAYOUT(SUFFIX, TYPE, KEY, VALUE, KOWN, VOWN)                       \
static void test##SUFFIX(void) {                                              \
    int64_t baseline = seen_memory_used_bytes();                              \
    TYPE* map = HashMap_new##SUFFIX##_with_capacity(8192);                     \
    int64_t count = hashmap_max_entries(map->capacity);                       \
    for (int64_t i = 0; i < count; i++) {                                    \
        KEY key = key_##KOWN(i); VALUE value = key_##VOWN(i);                \
        assert(HashMap_insert##SUFFIX(map, key, value));                     \
        lend_end_##KOWN(key); lend_end_##VOWN(value);                         \
    }                                                                         \
    void* old_keys = map->keys; void* old_values = map->values;               \
    void* old_states = map->states; int64_t old_capacity = map->capacity;      \
    SeenHashMapCallbacks old_callbacks = *hashmap_callbacks(map);              \
    /* Force normal tryPut to fail its first real growth. */                  \
    KEY failed_key = key_##KOWN(count); VALUE failed_value = key_##VOWN(count); \
    seen_memory_set_limit_bytes(committed() + 8192);                          \
    int64_t result = HashMap_tryPut##SUFFIX(map, failed_key, failed_value, NULL, NULL); \
    seen_memory_set_limit_bytes(0); release_result(result, false);            \
    lend_end_##KOWN(failed_key); lend_end_##VOWN(failed_value);                \
    assert(map->length == count && map->capacity == old_capacity);            \
    assert(map->keys == old_keys && map->values == old_values && map->states == old_states); \
    /* Fail each one of keys, values, and states; all speculative storage     \
     * must roll back without retaining String counts or table reservations. */ \
    const int64_t capacity = 262144;                                          \
    int64_t bytes[] = { capacity * (int64_t)sizeof(KEY),                       \
        capacity * (int64_t)(sizeof(KEY) + sizeof(VALUE)),                     \
        capacity * (int64_t)(sizeof(KEY) + sizeof(VALUE) + 1) };               \
    for (int stage = 0; stage < 3; stage++) {                                \
        int64_t before = seen_memory_used_bytes();                            \
        seen_memory_set_limit_bytes(committed() + bytes[stage] - 1024);       \
        result = HashMap_tryReserve##SUFFIX(map, 100000);                     \
        seen_memory_set_limit_bytes(0); release_result(result, false);        \
        assert(seen_memory_used_bytes() == before);                           \
        assert(map->keys == old_keys && map->values == old_values && map->states == old_states); \
        assert(map->capacity == old_capacity && map->length == count);        \
        assert(memcmp(hashmap_callbacks(map), &old_callbacks,                 \
            sizeof(old_callbacks)) == 0);                                    \
    }                                                                         \
    for (int64_t i = 0; i < count; i++) {                                    \
        KEY key = key_##KOWN(i);                                              \
        assert(value_equal_##VOWN(HashMap_getUnchecked##SUFFIX(map, key), i)); \
        lend_end_##KOWN(key);                                                 \
    }                                                                         \
    release_result(HashMap_tryReserve##SUFFIX(map, INT64_MAX), false);         \
    release_result(HashMap_tryReserve##SUFFIX(map, -1), false);                \
    /* An update at the growth boundary needs no table allocation. */        \
    KEY key = key_##KOWN(0); VALUE value = key_##VOWN(42);                    \
    seen_memory_set_limit_bytes(committed() + 8192);                          \
    result = HashMap_tryPut##SUFFIX(map, key, value, NULL, NULL);              \
    seen_memory_set_limit_bytes(0); release_result(result, true);             \
    assert(map->capacity == old_capacity && map->length == count);            \
    assert(value_equal_##VOWN(HashMap_getUnchecked##SUFFIX(map, key), 42));    \
    lend_end_##KOWN(key); lend_end_##VOWN(value);                              \
    /* A different-key retry must be visible, not a ghost duplicate. */       \
    key = key_##KOWN(count + 1); value = key_##VOWN(77);                     \
    release_result(HashMap_tryPut##SUFFIX(map, key, value, NULL, NULL), true);  \
    assert(map->length == count + 1);                                        \
    assert(value_equal_##VOWN(HashMap_getUnchecked##SUFFIX(map, key), 77));    \
    lend_end_##KOWN(key); lend_end_##VOWN(value);                              \
    HashMap_free##SUFFIX(map);                                                \
    assert(seen_memory_used_bytes() == baseline);                             \
}
TEST_LAYOUT(, SeenHashMap, int64_t, int64_t, i64, i64)
TEST_LAYOUT(_str, SeenHashMapStr, SeenString, int64_t, str, i64)
TEST_LAYOUT(_str_str, SeenHashMapStrStr, SeenString, SeenString, str, str)
TEST_LAYOUT(_int_str, SeenHashMapIntStr, int64_t, SeenString, i64, str)

static void* take_map_result(int64_t handle) {
    SeenResult* result = (SeenResult*)handle;
    assert(result && result->isOk && result->okStorage->len == 1);
    void* map = ((void**)result->okStorage->data)[0];
    ((void**)result->okStorage->data)[0] = NULL;
    seen_arr_free(result->okStorage);
    seen_arr_free(result->errStorage);
    seen_runtime_free_budgeted(result, sizeof(*result));
    return map;
}
#define TEST_NEW(SUFFIX, TYPE, KEY, VALUE)                                    \
static void test_new##SUFFIX(void) {                                          \
    TYPE* warm = take_map_result(HashMap_tryWithCapacity##SUFFIX(16));         \
    HashMap_free##SUFFIX(warm);                                               \
    release_result(HashMap_tryWithCapacity##SUFFIX(INT64_MAX), false);         \
    int64_t before = seen_memory_used_bytes();                                \
    TYPE* map = take_map_result(HashMap_tryWithCapacity##SUFFIX(33));          \
    assert(map->capacity == 64 && map->length == 0);                           \
    assert(hashmap_callbacks(map)->drop_key == NULL);                         \
    assert(hashmap_callbacks(map)->drop_value == NULL);                       \
    HashMap_free##SUFFIX(map);                                                \
    assert(seen_memory_used_bytes() == before);                               \
    int64_t old_limit = seen_memory_limit_bytes();                            \
    for (int stage = 0; stage < 3; ++stage) {                                \
        int64_t room = 8192;                                                 \
        if (stage > 0) room += 4096 * (int64_t)sizeof(KEY);                  \
        if (stage > 1) room = 4096 * (int64_t)(sizeof(KEY) + sizeof(VALUE))  \
            + 2048;                                                         \
        seen_memory_set_limit_bytes(committed() + room);                           \
        int64_t failed = HashMap_tryWithCapacity##SUFFIX(4096);              \
        seen_memory_set_limit_bytes(old_limit);                                    \
        release_result(failed, false);                                       \
        assert(seen_memory_used_bytes() == before);                           \
    }                                                                         \
    map = take_map_result(HashMap_tryWithCapacity##SUFFIX(4096));             \
    assert(map->capacity == 4096 && map->length == 0);                         \
    HashMap_free##SUFFIX(map);                                                \
    assert(seen_memory_used_bytes() == before);                               \
}
TEST_NEW(, SeenHashMap, int64_t, int64_t)
TEST_NEW(_str, SeenHashMapStr, SeenString, int64_t)
TEST_NEW(_str_str, SeenHashMapStrStr, SeenString, SeenString)
TEST_NEW(_int_str, SeenHashMapIntStr, int64_t, SeenString)
#undef TEST_NEW

/* Region rollback keeps speculative bump storage alive until the scope exits.
 * It must never publish a partial map, or leak that storage past the scope. */
#define TEST_REGION_NEW(SUFFIX, TYPE, KEY, VALUE)                            \
static void test_region_new##SUFFIX(void) {                                 \
    int64_t before = seen_memory_used_bytes();                              \
    int64_t previous_limit = seen_memory_limit_bytes();                      \
    void* region = seen_region_scope_enter(4096, 0);                         \
    TYPE* map = take_map_result(HashMap_tryWithCapacity##SUFFIX(33));         \
    assert(seen_region_owns(map) && seen_region_owns(map->keys));             \
    assert(seen_region_owns(map->values) && seen_region_owns(map->states));   \
    assert(map->capacity == 64 && map->length == 0);                         \
    HashMap_free##SUFFIX(map);                                              \
    seen_region_scope_exit(region);                                         \
    assert(seen_memory_used_bytes() == before);                             \
    for (int stage = 0; stage < 3; ++stage) {                              \
        region = seen_region_scope_enter(4096, 0);                          \
        int64_t used = seen_region_scope_used(region);                       \
        int64_t room = 8192;                                               \
        if (stage > 0) room += 262144 * (int64_t)sizeof(KEY);               \
        if (stage > 1) room += 262144 * (int64_t)sizeof(VALUE);             \
        seen_memory_set_limit_bytes(committed() + room);                    \
        int64_t failed = HashMap_tryWithCapacity##SUFFIX(262144);            \
        seen_memory_set_limit_bytes(previous_limit);                        \
        release_result(failed, false);                                     \
        /* Header and any successful speculative buffers remain regional. */ \
        assert(seen_region_scope_used(region) > used);                      \
        seen_region_scope_exit(region);                                    \
        assert(seen_memory_used_bytes() == before);                         \
    }                                                                       \
    region = seen_region_scope_enter(4096, 0);                              \
    map = take_map_result(HashMap_tryWithCapacity##SUFFIX(4096));             \
    assert(map->capacity == 4096 && map->length == 0);                       \
    assert(seen_region_owns(map->states));                                  \
    HashMap_free##SUFFIX(map);                                              \
    seen_region_scope_exit(region);                                         \
    assert(seen_memory_used_bytes() == before);                             \
}
TEST_REGION_NEW(, SeenHashMap, int64_t, int64_t)
TEST_REGION_NEW(_str, SeenHashMapStr, SeenString, int64_t)
TEST_REGION_NEW(_str_str, SeenHashMapStrStr, SeenString, SeenString)
TEST_REGION_NEW(_int_str, SeenHashMapIntStr, int64_t, SeenString)
#undef TEST_REGION_NEW

#define TEST_HELPERS(SUFFIX, TYPE, KEY, VALUE, KOWN, VOWN)                    \
static void test_helpers##SUFFIX(void) {                                    \
    int64_t baseline = seen_memory_used_bytes();                            \
    TYPE* map = HashMap_new##SUFFIX##_with_capacity(8192);                   \
    seen_hashmap_native_initializeBuckets##SUFFIX(map);                                 \
    KEY key = key_##KOWN(7); VALUE value = key_##VOWN(11);                  \
    int64_t hash = seen_hashmap_native_hashKey##SUFFIX(map, key);                        \
    int64_t slot = seen_hashmap_native_bucketIndex##SUFFIX(map, hash);                   \
    assert(slot >= 0 && slot < map->capacity);                              \
    assert(seen_hashmap_native_keysEqual##SUFFIX(map, key, key));                        \
    assert(seen_hashmap_native_findEntryIndex##SUFFIX(map, key) == -1);                  \
    seen_hashmap_native_writeEntry##SUFFIX(map, slot, key, value, hash);                 \
    lend_end_##VOWN(value);                                                 \
    assert(map->length == 1);                                               \
    assert(seen_hashmap_native_findEntryIndex##SUFFIX(map, key) == slot);                \
    value = key_##VOWN(12);                                                 \
    seen_hashmap_native_writeEntry##SUFFIX(map, slot, key, value, hash);                 \
    lend_end_##VOWN(value);                                                 \
    assert(map->length == 1);                                               \
    assert(value_equal_##VOWN(HashMap_getUnchecked##SUFFIX(map, key), 12));  \
    int64_t old_capacity = map->capacity;                                   \
    void* old_keys = map->keys; void* old_values = map->values;             \
    void* old_states = map->states;                                         \
    int64_t old_limit = seen_memory_limit_bytes();                           \
    seen_memory_set_limit_bytes(committed() + 8192);                        \
    int64_t failed = seen_hashmap_native_tryResize##SUFFIX(map);                         \
    seen_memory_set_limit_bytes(old_limit);                                 \
    release_result(failed, false);                                         \
    assert(map->capacity == old_capacity && map->length == 1);              \
    assert(map->keys == old_keys && map->values == old_values &&             \
        map->states == old_states);                                        \
    release_result(seen_hashmap_native_tryResize##SUFFIX(map), true);                   \
    assert(map->capacity == old_capacity * 2 && map->length == 1);           \
    seen_hashmap_native_resize##SUFFIX(map);                                           \
    assert(map->capacity == old_capacity * 4 && map->length == 1);           \
    seen_hashmap_native_reserve##SUFFIX(map, old_capacity * 4);                          \
    assert(hashmap_max_entries(map->capacity) >= old_capacity * 4);          \
    assert(value_equal_##VOWN(HashMap_getUnchecked##SUFFIX(map, key), 12));  \
    slot = seen_hashmap_native_findEntryIndex##SUFFIX(map, key);                          \
    seen_hashmap_native_markRemoved##SUFFIX(map, slot);                                 \
    assert(map->length == 0 && map->tombstones == 0);                        \
    assert(seen_hashmap_native_findEntryIndex##SUFFIX(map, key) == -1);                  \
    value = key_##VOWN(13);                                                 \
    seen_hashmap_native_insertWithHash##SUFFIX(map, key, value, hash);                   \
    lend_end_##VOWN(value);                                                 \
    assert(map->length == 1);                                               \
    assert(value_equal_##VOWN(HashMap_getUnchecked##SUFFIX(map, key), 13));  \
    lend_end_##KOWN(key);                                                   \
    HashMap_clear##SUFFIX(map);                                             \
    seen_hashmap_native_initializeBuckets##SUFFIX(map);                                 \
    HashMap_free##SUFFIX(map);                                              \
    assert(seen_memory_used_bytes() == baseline);                           \
}
TEST_HELPERS(, SeenHashMap, int64_t, int64_t, i64, i64)
TEST_HELPERS(_str, SeenHashMapStr, SeenString, int64_t, str, i64)
TEST_HELPERS(_str_str, SeenHashMapStrStr, SeenString, SeenString, str, str)
TEST_HELPERS(_int_str, SeenHashMapIntStr, int64_t, SeenString, i64, str)
#undef TEST_HELPERS

/* The error envelope must already exist when routed speculative allocations
 * consume the remaining budget. Failed bump storage dies only at scope exit. */
static void fill_route_tail(SeenRouteRegion* region);
#define TEST_REGION_FALLIBLE(SUFFIX, TYPE, KEY, VALUE, KOWN, VOWN)            \
static void test_region_fallible##SUFFIX(void) {                             \
    int64_t baseline = seen_memory_used_bytes();                            \
    int64_t previous_limit = seen_memory_limit_bytes();                      \
    void* region = seen_region_scope_enter(4096, 0);                         \
    TYPE* map = HashMap_new##SUFFIX##_with_capacity(8192);                   \
    int64_t count = hashmap_max_entries(map->capacity);                      \
    for (int64_t i = 0; i < count; ++i) {                                  \
        KEY key = key_##KOWN(i); VALUE value = key_##VOWN(i);              \
        HashMap_insert##SUFFIX(map, key, value);                            \
        lend_end_##KOWN(key); lend_end_##VOWN(value);                       \
    }                                                                       \
    void* keys = map->keys; void* values = map->values;                     \
    void* states = map->states; int64_t capacity = map->capacity;           \
    int64_t room[] = {8192, 262144 * (int64_t)sizeof(KEY) + 8192,            \
        262144 * (int64_t)(sizeof(KEY) + sizeof(VALUE)) + 8192};             \
    for (int stage = 0; stage < 3; ++stage) {                              \
        fill_route_tail(region);                                            \
        seen_memory_set_limit_bytes(committed() + room[stage]);             \
        fallibility_limit = seen_memory_limit_bytes();             \
        fallibility_step = "regional reserve"; fallibility_stage = stage;     \
        int64_t result = HashMap_tryReserve##SUFFIX(map, 100000);            \
        seen_memory_set_limit_bytes(previous_limit);                        \
        release_result(result, false);                                     \
        assert(map->keys == keys && map->values == values && map->states == states); \
        assert(map->capacity == capacity && map->length == count);          \
    }                                                                       \
    /* Exhaust already-reserved tail before requiring fresh growth. */        \
    fill_route_tail(region);                                                \
    seen_memory_set_limit_bytes(committed() + 8192);                        \
    fallibility_limit = seen_memory_limit_bytes();                        \
    fallibility_step = "regional resize"; fallibility_stage = -1;             \
    int64_t result = seen_hashmap_native_tryResize##SUFFIX(map);                         \
    seen_memory_set_limit_bytes(previous_limit);                            \
    release_result(result, false);                                         \
    KEY failed_key = key_##KOWN(count);                                    \
    VALUE failed_value = key_##VOWN(count);                                \
    /* Exhaust already-reserved tail before requiring fresh growth. */        \
    fill_route_tail(region);                                                \
    seen_memory_set_limit_bytes(committed() + 8192);                        \
    fallibility_limit = seen_memory_limit_bytes();                        \
    fallibility_step = "regional growing insertion";                         \
    result = HashMap_tryPut##SUFFIX(map, failed_key, failed_value, NULL, NULL); \
    seen_memory_set_limit_bytes(previous_limit);                            \
    release_result(result, false);                                         \
    lend_end_##KOWN(failed_key); lend_end_##VOWN(failed_value);              \
    assert(map->keys == keys && map->values == values && map->states == states); \
    assert(map->capacity == capacity && map->length == count);              \
    for (int64_t i = 0; i < count; ++i) {                                  \
        KEY key = key_##KOWN(i);                                            \
        assert(value_equal_##VOWN(HashMap_getUnchecked##SUFFIX(map, key), i)); \
        lend_end_##KOWN(key);                                               \
    }                                                                       \
    fallibility_limit = 0;                                                  \
    fallibility_step = "regional resize recovery";                           \
    release_result(seen_hashmap_native_tryResize##SUFFIX(map), true);                   \
    assert(map->capacity == capacity * 2 && map->length == count);          \
    KEY key = key_##KOWN(count); VALUE value = key_##VOWN(count);           \
    fallibility_step = "regional insertion recovery";                        \
    release_result(HashMap_tryPut##SUFFIX(map, key, value, NULL, NULL), true); \
    assert(map->length == count + 1);                                       \
    lend_end_##KOWN(key); lend_end_##VOWN(value);                            \
    HashMap_free##SUFFIX(map);                                              \
    seen_region_scope_exit(region);                                         \
    assert(seen_memory_used_bytes() == baseline);                           \
}
TEST_REGION_FALLIBLE(, SeenHashMap, int64_t, int64_t, i64, i64)
TEST_REGION_FALLIBLE(_str, SeenHashMapStr, SeenString, int64_t, str, i64)
TEST_REGION_FALLIBLE(_str_str, SeenHashMapStrStr, SeenString, SeenString, str, str)
TEST_REGION_FALLIBLE(_int_str, SeenHashMapIntStr, int64_t, SeenString, i64, str)
#undef TEST_REGION_FALLIBLE

static void fill_route_tail(SeenRouteRegion* region) {
    uintptr_t cursor = seen_route_align_up((uintptr_t)region->chunk->cursor, 16);
    if (cursor < (uintptr_t)region->chunk->end) {
        int64_t tail = (int64_t)((uintptr_t)region->chunk->end - cursor);
        assert(seen_route_alloc(region, tail, 16));
    }
    assert(seen_route_align_up((uintptr_t)region->chunk->cursor, 16) >=
        (uintptr_t)region->chunk->end);
}
static void test_region_small_metadata_admission(void) {
    int64_t before = seen_memory_used_bytes();
    int64_t previous_limit = seen_memory_limit_bytes();
    SeenRouteRegion* region = seen_region_scope_enter(4096, 0);
    assert(seen_route_alloc(region, 262144, 32));
    fill_route_tail(region);
    size_t preferred = region->next_chunk_bytes;
    assert(preferred > 8192);
    seen_memory_set_limit_bytes(committed() + 8192);
    void* metadata = seen_route_alloc(region, 32, 16);
    assert(metadata && ((uintptr_t)metadata & 15) == 0);
    assert(seen_route_owner(metadata) == region);
    assert(region->chunk->bytes == sizeof(SeenRouteChunk) + 16 + 32);
    assert(region->next_chunk_bytes == preferred);
    fill_route_tail(region);
    SeenRouteChunk* chunk = region->chunk;
    char* cursor = chunk->cursor;
    int64_t used = region->used;
    int64_t reserved = region->reserved;
    seen_memory_set_limit_bytes(committed() + 1);
    assert(!seen_route_alloc(region, 32, 16));
    assert(!seen_route_alloc(region, 32, 3));
    assert(!seen_route_alloc(region, 32, INT64_MAX));
    assert(!seen_route_alloc(region, 32, INT64_C(1) << 62));
    assert(!seen_route_alloc(region, INT64_MAX, 16));
    assert(region->chunk == chunk && chunk->cursor == cursor);
    assert(region->used == used && region->reserved == reserved);
    seen_memory_set_limit_bytes(previous_limit);
    seen_region_scope_exit(region);
    assert(seen_memory_used_bytes() == before);
}

static int64_t dropped_sum;
static void drop_value(int64_t value) { dropped_sum += value; }
static void test_helper_preconditions(void) {
    for (int operation = 0; operation < 5; ++operation) {
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0) {
            (void)freopen("/dev/null", "w", stderr);
            SeenHashMap* map = HashMap_new();
            int64_t hash = seen_hashmap_native_hashKey(map, 7);
            int64_t slot = seen_hashmap_native_bucketIndex(map, hash);
            if (operation == 0) seen_hashmap_native_markRemoved(map, slot);
            if (operation == 1) seen_hashmap_native_insertWithHash(map, 7, 11, hash ^ 1);
            if (operation == 2) seen_hashmap_native_writeEntry(map, slot, 7, 11, hash ^ 1);
            if (operation == 3) seen_hashmap_native_writeEntry(map, (slot + 1) & 15, 7, 11, hash);
            if (operation == 4) {
                HashMap_insert(map, 7, 11);
                seen_hashmap_native_initializeBuckets(map);
            }
            _exit(0);
        }
        int status = 0;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    }
}
static void test_helper_owned_callbacks(void) {
    SeenHashMap* map = HashMap_new();
    dropped_sum = 0;
    HashMap_setDropCallbacks(map, drop_value, drop_value);
    int64_t hash = seen_hashmap_native_hashKey(map, 5);
    seen_hashmap_native_writeEntry(map, seen_hashmap_native_bucketIndex(map, hash), 5, 10, hash);
    assert(dropped_sum == 0 && map->length == 1);
    seen_hashmap_native_insertWithHash(map, 5, 20, hash);
    assert(dropped_sum == 15 && map->length == 1);
    seen_hashmap_native_resize(map);
    seen_hashmap_native_markRemoved(map, seen_hashmap_native_findEntryIndex(map, 5));
    assert(dropped_sum == 40 && map->length == 0);
    HashMap_free(map);
    dropped_sum = 0;
}
static void test_owned_values(void) {
    SeenHashMap* map = HashMap_new();
    release_result(HashMap_tryPut(map, 1, 10, NULL, drop_value), true);
    release_result(HashMap_tryPut(map, 1, 20, NULL, drop_value), true);
    assert(dropped_sum == 10);
    while (map->length < hashmap_max_entries(map->capacity))
        HashMap_insert(map, map->length + 2, 0);
    seen_memory_set_limit_bytes(committed());
    int64_t requested = 0;
    assert(!hashmap_try_put_raw(map, 100, 30, NULL, drop_value, &requested));
    seen_memory_set_limit_bytes(0);
    assert(dropped_sum == 40 && map->length == 11);
    seen_hashmap_drop_values(map, drop_value);
    assert(dropped_sum == 60);
    HashMap_free(map);
}
static int64_t vec_owned_drops;
static void drop_vec_owner(int64_t value) {
    assert(value != 0);
    ++vec_owned_drops;
    seen_runtime_free_budgeted((void*)value, sizeof(int64_t));
}
static void test_vec_owned_failure(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenVec* vec = Vec_new();
    Vec_ensureCapacity(vec, 8192);
    while (vec->length < vec->capacity) Vec_push(vec, 0);
    int64_t capacity = vec->capacity;
    void* data = vec->data;
    /* Warm result allocations before denying only the much larger growth. */
    release_result(Vec_tryEnsureCapacity(vec, capacity), true);
    int64_t owner = (int64_t)seen_try_malloc(sizeof(int64_t));
    assert(owner);
    seen_memory_set_limit_bytes(committed() + 8192);
    int64_t result = Vec_tryPushOwned(vec, owner, drop_vec_owner);
    seen_memory_set_limit_bytes(0);
    release_result(result, false);
    assert(vec_owned_drops == 1 && vec->length == capacity);
    assert(vec->capacity == capacity && vec->data == data);
    /* A successful transfer stays alive until collection cleanup. */
    owner = (int64_t)seen_try_malloc(sizeof(int64_t));
    release_result(Vec_tryPushOwned(vec, owner, drop_vec_owner), true);
    assert(vec_owned_drops == 1 && Vec_get(vec, capacity) == owner);
    drop_vec_owner(Vec_pop(vec));
    assert(vec_owned_drops == 2);
    Vec_clear(vec); Vec_free(vec);
    /* A null destination still consumes its owned argument exactly once. */
    owner = (int64_t)seen_try_malloc(sizeof(int64_t));
    release_result(Vec_tryPushOwned(NULL, owner, drop_vec_owner), false);
    assert(vec_owned_drops == 3);
    assert(seen_memory_used_bytes() == baseline);
}
static void test_vec_strings(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenVecStr* vec = Vec_new_str();
    SeenString first = seen_cstr_to_str("dynamic-first");
    SeenString second = seen_cstr_to_str("dynamic-second");
    Vec_push_str(vec, first);
    assert(seen_str_header(first) == 2);
    Vec_set_str(vec, 0, second);
    assert(seen_str_header(first) == 1 && seen_str_header(second) == 2);
    Vec_set_str(vec, 0, Vec_get_str(vec, 0));
    assert(seen_str_header(second) == 2);
    Vec_insert_str(vec, 0, first);
    release_result(Vec_tryPush_str(vec, second), true);
    seen_str_release(first); seen_str_release(second);
    SeenString popped = Vec_pop_str(vec);
    seen_str_release(popped);
    SeenString removed = Vec_remove_str(vec, 0);
    seen_str_release(removed);
    Vec_clear_str(vec);
    assert(vec->length == 0);
    SeenString last = seen_cstr_to_str("dynamic-last");
    Vec_push_str(vec, last); seen_str_release(last);
    Vec_free_str(vec);
    assert(seen_memory_used_bytes() == baseline);
}
static void test_regions_and_views(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenHashMapIntStr* heap = HashMap_new_int_str();
    SeenString text = seen_cstr_to_str("heap-string");
    void* region = seen_region_scope_enter(0, 0);
    SeenHashMapStrStr* inner = HashMap_new_str_str();
    SeenVecStr* vec = Vec_new_str();
    HashMap_insert_str_str(inner, text, text);
    Vec_push_str(vec, text);
    assert(seen_str_header(text) == 4);
    HashMap_free_str_str(inner); Vec_free_str(vec);
    assert(seen_str_header(text) == 1);
    release_result(HashMap_tryReserve_int_str(heap, 1000), true);
    assert(!seen_region_owns(heap->keys) && !seen_region_owns(heap->values));
    /* The input is a marked view. A heap destination must copy its bytes
       onto the heap even while a different region is the routing target. */
    char* block = (char*)seen_region_scope_alloc(region, 32, 8);
    memcpy(block + 8, "borrowed-view", 14);
    seen_str_mark_view_buffer(block + 8);
    SeenString view = {13, block + 8};
    release_result(HashMap_tryPut_int_str(heap, 1, view, NULL, NULL), true);
    SeenString saved = HashMap_getUnchecked_int_str(heap, 1);
    assert(saved.data != view.data && !seen_region_owns(saved.data));
    seen_region_scope_exit(region);
    assert(memcmp(saved.data, "borrowed-view", 13) == 0);
    seen_str_release(text); HashMap_free_int_str(heap);
    assert(seen_memory_used_bytes() == baseline);
}
int main(void) {
    seen_string_rc_enable();
    test(); test_str(); test_str_str(); test_int_str();
    test_new(); test_new_str(); test_new_str_str(); test_new_int_str();
    test_region_new(); test_region_new_str();
    test_region_new_str_str(); test_region_new_int_str();
    test_helpers(); test_helpers_str(); test_helpers_str_str(); test_helpers_int_str();
    test_region_small_metadata_admission();
    test_region_fallible(); test_region_fallible_str();
    test_region_fallible_str_str(); test_region_fallible_int_str();
    test_helper_preconditions(); test_helper_owned_callbacks(); test_owned_values(); test_vec_owned_failure(); test_vec_strings(); test_regions_and_views();
    puts("PASS: native Map four-layout allocation rollback and Map/Vec String ownership");
    return 0;
}
