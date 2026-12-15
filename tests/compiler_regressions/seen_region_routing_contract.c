// Contract test for region routing and the hardened region handles, built
// against the whole runtime (seen_runtime.c + seen_region.c) with
// -fsanitize=address and -fsanitize=undefined by
// tests/misc_root_tests/seen_link_runtime_abi.sh.

#include "seen_runtime.h"
#include "seen_link.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

void* seen_pool_alloc(int64_t size);
void seen_pool_free(void* ptr, int64_t size);
void* seen_checked_aligned_alloc(int64_t alignment, int64_t size);
void seen_arr_free(SeenArray* arr);
int64_t seen_region_create(int64_t size, int64_t strategy);
void seen_region_destroy(int64_t region);
void seen_region_reset(int64_t region);
int64_t seen_region_alloc_handle(int64_t region, int64_t size);
int64_t seen_region_deref_handle(int64_t handle);
int64_t seen_region_try_deref_handle(int64_t handle);
int64_t seen_region_handle_valid(int64_t handle);

static int checks_run;

#define CHECK(condition)                                                        \
    do {                                                                        \
        checks_run++;                                                           \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

// Runs `body` in a child and reports whether it died with SIGABRT after
// printing `expected` on stderr.
static int child_panics(void (*body)(void), const char* expected) {
    int pipe_fds[2];
    if (pipe(pipe_fds) != 0) return 0;
    fflush(NULL);
    pid_t child = fork();
    if (child == 0) {
        dup2(pipe_fds[1], 2);
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        body();
        _exit(0);
    }
    close(pipe_fds[1]);
    char output[2048];
    size_t used = 0;
    ssize_t got;
    while ((got = read(pipe_fds[0], output + used, sizeof(output) - 1 - used)) > 0) {
        used += (size_t)got;
        if (used >= sizeof(output) - 1) break;
    }
    output[used] = 0;
    close(pipe_fds[0]);
    int status = 0;
    waitpid(child, &status, 0);
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT &&
        strstr(output, expected) != NULL;
}

// --- pool, malloc and release inside a region ------------------------------

static void test_pool_and_malloc_routing(void) {
    int64_t used_before = seen_memory_used_bytes();
    void* heap_small = seen_pool_alloc(48);
    CHECK(seen_region_owns(heap_small) == 0);

    void* region = seen_region_scope_enter(0, 0);
    CHECK(seen_region_scope_depth() == 1);

    void* small = seen_pool_alloc(48);
    void* big = seen_checked_malloc(4000);
    void* aligned = seen_checked_aligned_alloc(64, 256);
    CHECK(seen_region_owns(small) == 1);
    CHECK(seen_region_owns(big) == 1);
    CHECK(seen_region_owns(aligned) == 1);
    CHECK(((uintptr_t)small & 15) == 0);
    CHECK(((uintptr_t)aligned & 63) == 0);
    memset(small, 1, 48);
    memset(big, 2, 4000);
    memset(aligned, 3, 256);

    // Release of a region-owned value is a no-op and keeps the budget exact.
    int64_t used_inside = seen_memory_used_bytes();
    seen_pool_free(small, 48);
    seen_checked_free(big, 4000);
    seen_aligned_buffer_free(aligned, 256, 64);
    CHECK(seen_memory_used_bytes() == used_inside);
    CHECK(((unsigned char*)small)[47] == 1);
    CHECK(((unsigned char*)big)[3999] == 2);
    CHECK(((unsigned char*)aligned)[255] == 3);
    // Double release is equally harmless.
    seen_pool_free(small, 48);
    seen_checked_free(big, 4000);
    CHECK(seen_memory_used_bytes() == used_inside);

    // A heap value released inside the region is really released.
    void* heap_big = NULL;
    int64_t token = seen_region_outside_begin();
    heap_big = seen_checked_malloc(1000);
    seen_region_outside_end(token);
    CHECK(seen_region_owns(heap_big) == 0);
    int64_t with_heap = seen_memory_used_bytes();
    seen_checked_free(heap_big, 1000);
    CHECK(seen_memory_used_bytes() == with_heap - 1000);

    // Realloc of a region block stays in the region, in place when newest.
    char* grow = (char*)seen_checked_realloc(NULL, 0, 100);
    CHECK(seen_region_owns(grow) == 1);
    memset(grow, 7, 100);
    char* grown = (char*)seen_checked_realloc(grow, 100, 5000);
    CHECK(grown == grow);
    CHECK(grown[99] == 7);
    (void)seen_pool_alloc(16);
    char* moved = (char*)seen_checked_realloc(grown, 5000, 300000);
    CHECK(moved != grown);
    CHECK(seen_region_owns(moved) == 1);
    CHECK(moved[99] == 7);
    memset(moved, 9, 300000);

    // Pool-sized blocks keep the heap pool's alignment: 16 for sizes that are
    // multiples of 16 (classes with vector fields), at least 8 otherwise.
    for (int i = 0; i < 64; i++) {
        void* odd = seen_pool_alloc(24);              // skews the cursor by 8
        CHECK(((uintptr_t)odd & 7) == 0);
        void* vector_class = seen_pool_alloc(48);
        CHECK(((uintptr_t)vector_class & 15) == 0);
        void* small_vector_class = seen_pool_alloc(16 + 16 * (i & 3));
        CHECK(((uintptr_t)small_vector_class & 15) == 0);
    }
    void* heap_vector_class = NULL;
    int64_t pool_token = seen_region_outside_begin();
    heap_vector_class = seen_pool_alloc(48);
    seen_region_outside_end(pool_token);
    CHECK(((uintptr_t)heap_vector_class & 15) == 0);
    seen_pool_free(heap_vector_class, 48);

    seen_region_scope_exit(region);
    CHECK(seen_region_scope_depth() == 0);
    CHECK(seen_region_owns(small) == 0);
    seen_pool_free(heap_small, 48);
    CHECK(seen_memory_used_bytes() == used_before);
}

// --- arrays and strings ----------------------------------------------------

static void test_array_routing(void) {
    int64_t used_before = seen_memory_used_bytes();
    SeenArray* outer = seen_arr_new_ptr_ptr();
    SeenArray* outer_empty = seen_arr_new_filled_i64(0, 0);
    CHECK(seen_region_owns(outer) == 0);

    void* region = seen_region_scope_enter(4096, 0);
    SeenArray* inner = seen_arr_new_ptr_ptr();
    CHECK(seen_region_owns(inner) == 1);
    CHECK(seen_region_owns(inner->data) == 1);
    for (int64_t i = 0; i < 200000; i++) seen_arr_push_i64(inner, i * 3);
    CHECK(seen_region_owns(inner->data) == 1);
    CHECK(inner->len == 200000);
    for (int64_t i = 0; i < 200000; i += 997) CHECK(seen_arr_get_i64(inner, i) == i * 3);
    CHECK(seen_region_scope_used(region) > 200000 * 8);

    // Allocation follows the owner: a heap array grown while the region is
    // routing keeps a heap buffer and survives the region.
    for (int64_t i = 0; i < 5000; i++) seen_arr_push_i64(outer, i);
    CHECK(seen_region_owns(outer->data) == 0);
    void* strings_region_buffer = NULL;

    // Strings built inside the region are region-owned.
    void* builder = StringBuilder_new();
    CHECK(seen_region_owns(builder) == 1);
    SeenString piece = { 5, "hello" };
    for (int i = 0; i < 100; i++) StringBuilder_append(builder, piece);
    SeenString joined = StringBuilder_toString(builder);
    CHECK(joined.len == 500);
    CHECK(seen_region_owns(joined.data) == 1);
    CHECK(memcmp(joined.data + 495, "hello", 5) == 0);
    seen_string_release_owned(joined);          // no-op
    CHECK(joined.data[0] == 'h');
    SeenString number = seen_int_to_string(123456789);
    CHECK(number.len == 9);
    (void)strings_region_buffer;

    // A region array grown inside `outside { }` or a nested region stays in
    // its own region.
    int64_t token = seen_region_outside_begin();
    CHECK(seen_region_route_target() == 0);
    for (int64_t i = 0; i < 300000; i++) seen_arr_push_i64(inner, i);
    CHECK(seen_region_owns(inner->data) == 1);
    SeenArray* promoted = seen_arr_new_ptr_ptr();   // heap: routing is suspended
    CHECK(seen_region_owns(promoted) == 0);
    seen_arr_push_i64(promoted, 42);
    seen_region_outside_end(token);

    void* nested = seen_region_scope_enter(0, 0);
    SeenArray* nested_array = seen_arr_new_ptr_ptr();
    for (int64_t i = 0; i < 1000; i++) seen_arr_push_i64(nested_array, i);
    void* inner_buffer_before = inner->data;
    for (int64_t i = 0; i < 600000; i++) seen_arr_push_i64(inner, i);
    CHECK(inner->data != inner_buffer_before);
    // The first buffer of an empty heap array goes to the heap.
    seen_arr_push_i64(outer_empty, 5);
    CHECK(seen_region_owns(outer_empty->data) == 0);
    // Freeing a region array clears its header but releases nothing: the
    // buffer stays owned by the region and readable until the region ends.
    int64_t* nested_buffer = (int64_t*)nested_array->data;
    seen_arr_free(nested_array);
    CHECK(seen_region_owns(nested_buffer) == 1);
    CHECK(seen_region_owns(nested_array) == 1);
    CHECK(nested_buffer[999] == 999);
    seen_region_scope_exit(nested);
    // `inner` grew while `nested` was the target; its buffer must have gone
    // to its own region and still be valid now that `nested` is gone.
    CHECK(seen_region_owns(inner->data) == 1);
    CHECK(seen_arr_get_i64(inner, 1099999) == 599999);
    CHECK(seen_arr_get_i64(inner, 0) == 0);

    seen_region_scope_exit(region);

    CHECK(outer->len == 5000);
    CHECK(seen_arr_get_i64(outer, 4999) == 4999);
    CHECK(seen_arr_get_i64(outer_empty, 0) == 5);
    CHECK(seen_arr_get_i64(promoted, 0) == 42);
    seen_arr_free(outer);
    seen_arr_free(outer_empty);
    seen_arr_free(promoted);
    CHECK(seen_memory_used_bytes() == used_before);
}

// --- bulk release, many regions, unwind ------------------------------------

static void test_bulk_release_and_unwind(void) {
    int64_t used_before = seen_memory_used_bytes();
    for (int round = 0; round < 2000; round++) {
        void* region = seen_region_scope_enter(0, 0);
        for (int i = 0; i < 50; i++) {
            SeenArray* array = seen_arr_new_ptr_ptr();
            for (int64_t k = 0; k < 20; k++) seen_arr_push_i64(array, k);
            (void)seen_pool_alloc(24 + (i % 5) * 8);
        }
        seen_region_scope_exit(region);
    }
    CHECK(seen_memory_used_bytes() == used_before);

    int64_t mark = seen_region_scope_mark();
    int64_t target = seen_region_route_target();
    void* a = seen_region_scope_enter(0, 0);
    (void)a;
    (void)seen_region_scope_enter(0, 0);
    (void)seen_region_outside_begin();
    (void)seen_region_scope_enter(0, 0);
    (void)seen_pool_alloc(64);
    CHECK(seen_region_scope_depth() == 3);
    seen_region_scope_unwind(mark, target);
    CHECK(seen_region_scope_depth() == 0);
    CHECK(seen_region_route_target() == 0);
    CHECK(seen_memory_used_bytes() == used_before);
}

static void exit_wrong_order(void) {
    void* outer = seen_region_scope_enter(0, 0);
    (void)seen_region_scope_enter(0, 0);
    seen_region_scope_exit(outer);
}

// --- legacy region handles -------------------------------------------------

static int64_t stale_handle;
static void deref_stale(void) { (void)seen_region_deref_handle(stale_handle); }
static void deref_garbage(void) { (void)seen_region_deref_handle(0x0000000000FFFFFFLL); }

static void test_region_handles(void) {
    int64_t region = seen_region_create(1 << 20, 1);
    CHECK(region != 0);
    int64_t first = seen_region_alloc_handle(region, 64);
    CHECK(seen_region_handle_valid(first) == 1);
    CHECK(seen_region_deref_handle(first) != 0);
    CHECK(seen_region_try_deref_handle(first) == seen_region_deref_handle(first));

    seen_region_reset(region);
    CHECK(seen_region_handle_valid(first) == 0);
    CHECK(seen_region_try_deref_handle(first) == 0);
    stale_handle = first;
    CHECK(child_panics(deref_stale, "PANIC: region.stale: region handle used after its region was destroyed or reset"));
    CHECK(child_panics(deref_garbage, "PANIC: region.stale:"));

    // Generation truncation: recycle handle slots far past 65536 generations.
    // No handle issued earlier may ever validate again, and every live handle
    // must round-trip through the packed int64 form.
    enum { KEEP = 512 };
    int64_t kept[KEEP];
    int kept_count = 0;
    for (int cycle = 0; cycle < 150000; cycle++) {
        int64_t handle = seen_region_alloc_handle(region, 16);
        CHECK(seen_region_handle_valid(handle) == 1);
        CHECK(seen_region_handle_valid(first) == 0);
        if ((cycle % 293) == 0 && kept_count < KEEP) kept[kept_count++] = handle;
        seen_region_reset(region);
        CHECK(seen_region_handle_valid(handle) == 0);
    }
    int64_t live = seen_region_alloc_handle(region, 16);
    CHECK(seen_region_handle_valid(live) == 1);
    for (int i = 0; i < kept_count; i++) {
        CHECK(kept[i] != live);
        CHECK(seen_region_handle_valid(kept[i]) == 0);
    }

    seen_region_destroy(region);
    CHECK(seen_region_handle_valid(live) == 0);
    CHECK(seen_region_try_deref_handle(live) == 0);
}

// --- runtime containers ---------------------------------------------------

void* Vec_new(void);
void Vec_push(void* vec, int64_t value);
int64_t Vec_get(void* vec, int64_t index);
int64_t Vec_len(void* vec);
void* Vec_new_str(void);
void Vec_push_str(void* vec, SeenString value);
SeenString Vec_get_str(void* vec, int64_t index);
void* HashMap_new(void);
bool HashMap_insert(void* map, int64_t key, int64_t value);
int64_t HashMap_size(void* map);
void* HashMap_new_str(void);
bool HashMap_insert_str(void* map, SeenString key, int64_t value);
void* BTreeMap_new(void);
bool BTreeMap_insert(void* map, int64_t key, int64_t value);
int64_t BTreeMap_getUnchecked(void* map, int64_t key);
bool BTreeMap_containsKey(void* map, int64_t key);
void* LinkedList_new(void);
void LinkedList_pushBack(void* list, int64_t value);
int64_t LinkedList_size(void* list);
void* Map_new(void);
int64_t Map_put(void* map, SeenString key, int64_t value);
int64_t Map_get(void* map, SeenString key);
void seen_small_vec_push_i64(int64_t handle, int64_t value);
int64_t seen_small_vec_get_i64(int64_t handle, int64_t index);
void* seen_i64_buffer_new(int64_t capacity);
void seen_i64_buffer_push(void* handle, int64_t value);
int64_t seen_i64_buffer_get(void* handle, int64_t index);
void seen_primitive_buffer_release(void* handle);
int64_t seen_byte_array_get(void* handle, int64_t index);
void seen_byte_array_release(void* handle);

// One of each runtime container family, filled with `n` elements.
typedef struct Containers {
    void* vec;
    void* vec_str;
    void* hash;
    void* hash_str;
    void* btree;
    void* list;
    void* map;
    int64_t small;
    void* bytes;
    void* ints;
} Containers;

static char key_text[64];
static SeenString make_key(int64_t i) {
    int len = snprintf(key_text, sizeof(key_text), "key-%lld", (long long)i);
    SeenString key = { len, key_text };
    return key;
}

static void containers_new(Containers* c) {
    c->vec = Vec_new();
    c->vec_str = Vec_new_str();
    c->hash = HashMap_new();
    c->hash_str = HashMap_new_str();
    c->btree = BTreeMap_new();
    c->list = LinkedList_new();
    c->map = Map_new();
    c->small = seen_small_vec_new(4);
    c->bytes = seen_byte_array_new(4);
    c->ints = seen_i64_buffer_new(4);
}

// Map keys are copied; HashMap<String,_> and Vec<String> keep the caller's
// bytes, so those get string literals that outlive every container.
static const char* const literal_keys[] = {"alpha", "beta", "gamma", "delta"};

static void containers_fill(Containers* c, int64_t from, int64_t to) {
    for (int64_t i = from; i < to; i++) {
        Vec_push(c->vec, i * 3);
        SeenString literal = { (int64_t)strlen(literal_keys[i & 3]), (char*)literal_keys[i & 3] };
        Vec_push_str(c->vec_str, literal);
        HashMap_insert(c->hash, i, i + 1);
        if (i < 4) HashMap_insert_str(c->hash_str, literal, i);
        BTreeMap_insert(c->btree, i, i * 5);
        LinkedList_pushBack(c->list, i);
        Map_put(c->map, make_key(i), i * 7);
        seen_small_vec_push_i64(c->small, i);
        seen_byte_array_push(c->bytes, i & 255);
        seen_i64_buffer_push(c->ints, i * 11);
    }
}

static void containers_verify(Containers* c, int64_t n) {
    CHECK(Vec_len(c->vec) == n);
    CHECK(HashMap_size(c->hash) == n);
    CHECK(LinkedList_size(c->list) == n);
    for (int64_t i = 0; i < n; i += 97) {
        CHECK(Vec_get(c->vec, i) == i * 3);
        CHECK(Vec_get_str(c->vec_str, i).len == (int64_t)strlen(literal_keys[i & 3]));
        CHECK(BTreeMap_getUnchecked(c->btree, i) == i * 5);
        CHECK(Map_get(c->map, make_key(i)) == i * 7);
        CHECK(seen_small_vec_get_i64(c->small, i) == i);
        CHECK(seen_byte_array_get(c->bytes, i) == (i & 255));
        CHECK(seen_i64_buffer_get(c->ints, i) == i * 11);
    }
}

// Storage pointer of each container (first field; Map's keys are second).
static void containers_storage(Containers* c, void* storage[10]) {
    storage[0] = *(void**)c->vec;
    storage[1] = *(void**)c->vec_str;
    storage[2] = *(void**)c->hash;
    storage[3] = *(void**)c->hash_str;
    storage[4] = *(void**)c->btree;
    storage[5] = *(void**)c->list;
    storage[6] = ((void**)c->map)[1];
    storage[7] = *(void**)(uintptr_t)c->small;
    storage[8] = *(void**)c->bytes;
    storage[9] = *(void**)c->ints;
}

static void containers_free(Containers* c) {
    Vec_free(c->vec);
    Vec_free_str(c->vec_str);
    HashMap_free(c->hash);
    HashMap_free_str(c->hash_str);
    BTreeMap_free(c->btree);
    LinkedList_free(c->list);
    Map_free(c->map);
    seen_small_vec_free(c->small);
    // ByteArray and the primitive buffers keep their header by design; their
    // release frees the storage.
    seen_byte_array_release(c->bytes);
    seen_primitive_buffer_release(c->ints);
}

static void test_container_routing(void) {
    enum { N = 5000 };
    // Destroy functions return every byte of a heap container.
    int64_t used_start = seen_memory_used_bytes();
    Containers probe;
    containers_new(&probe);
    containers_fill(&probe, 0, N);
    containers_verify(&probe, N);
    containers_free(&probe);
    free(probe.bytes);
    seen_memory_release_bytes((int64_t)(3 * sizeof(int64_t)));
    free(probe.ints);
    seen_memory_release_bytes((int64_t)(4 * sizeof(int64_t)));
    CHECK(seen_memory_used_bytes() == used_start);

    // Heap containers made before the region.
    Containers heap;
    containers_new(&heap);
    containers_fill(&heap, 0, 10);

    void* region = seen_region_scope_enter(0, 0);
    Containers inner;
    containers_new(&inner);
    CHECK(seen_region_owns(inner.vec) && seen_region_owns(inner.vec_str) &&
          seen_region_owns(inner.hash) && seen_region_owns(inner.hash_str) &&
          seen_region_owns(inner.btree) && seen_region_owns(inner.list) &&
          seen_region_owns(inner.map) && seen_region_owns((void*)(uintptr_t)inner.small) &&
          seen_region_owns(inner.bytes) && seen_region_owns(inner.ints));
    containers_fill(&inner, 0, N);
    containers_verify(&inner, N);
    void* storage[10];
    containers_storage(&inner, storage);
    for (int i = 0; i < 10; i++) CHECK(seen_region_owns(storage[i]) == 1);

    // Allocation follows the owner: heap containers grown while the region
    // routes keep heap storage (they must survive the region).
    containers_fill(&heap, 10, N);
    containers_storage(&heap, storage);
    for (int i = 0; i < 10; i++) CHECK(seen_region_owns(storage[i]) == 0);

    // Region containers grown inside `outside { }` stay in their region.
    int64_t token = seen_region_outside_begin();
    containers_fill(&inner, N, 2 * N);
    containers_storage(&inner, storage);
    for (int i = 0; i < 10; i++) CHECK(seen_region_owns(storage[i]) == 1);
    seen_region_outside_end(token);
    containers_verify(&inner, 2 * N);

    // Destroying a region container leaves region-owned storage and the budget
    // alone; containers that own entry payloads (Vec<String>, HashMap,
    // BTreeMap) clear their entries before returning.
    int64_t used_inside = seen_memory_used_bytes();
    containers_free(&inner);
    CHECK(seen_memory_used_bytes() == used_inside);
    containers_storage(&inner, storage);
    for (int i = 0; i < 10; i++) CHECK(seen_region_owns(storage[i]) == 1);
    CHECK(HashMap_size(inner.hash) == 0);
    CHECK(!BTreeMap_containsKey(inner.btree, 0));
    CHECK(Vec_len(inner.vec_str) == 0);
    CHECK(Vec_len(inner.vec) == 2 * N);
    CHECK(LinkedList_size(inner.list) == 2 * N);
    for (int64_t i = 0; i < 2 * N; i += 97) {
        CHECK(Vec_get(inner.vec, i) == i * 3);
        CHECK(Map_get(inner.map, make_key(i)) == i * 7);
        CHECK(seen_small_vec_get_i64(inner.small, i) == i);
        CHECK(seen_byte_array_get(inner.bytes, i) == (i & 255));
        CHECK(seen_i64_buffer_get(inner.ints, i) == i * 11);
    }
    seen_region_scope_exit(region);

    // Heap containers are intact after the region and free exactly.
    containers_verify(&heap, N);
    containers_free(&heap);
    free(heap.bytes);
    seen_memory_release_bytes((int64_t)(3 * sizeof(int64_t)));
    free(heap.ints);
    seen_memory_release_bytes((int64_t)(4 * sizeof(int64_t)));
    CHECK(seen_memory_used_bytes() == used_start);
}

// --- link segments and the memory budget -----------------------------------

// Link segments are charged to the Seen memory budget when mapped and a
// reclaimed unit is credited back exactly; live objects count in used bytes
// while idle segment capacity counts in reserved bytes.
static void test_link_budget(void) {
    const int64_t size = 1016;                      // stride 1024, fresh class
    const int64_t stride = 1024;
    seen_link_free(seen_link_alloc(8));             // create this thread's heap
    int64_t used_before = seen_memory_used_bytes();
    int64_t total_before = used_before + seen_memory_reserved_bytes();
    void* objects[12];
    for (int i = 0; i < 12; i++) objects[i] = seen_link_alloc(size);
    CHECK(seen_memory_used_bytes() == used_before + 12 * stride);
    CHECK(seen_memory_used_bytes() + seen_memory_reserved_bytes() == total_before + (256 << 10));
    // Inside a routed region link objects still come from the link allocator.
    void* region = seen_region_scope_enter(0, 0);
    void* inside = seen_link_alloc(size);
    CHECK(seen_region_owns(inside) == 0);
    seen_link_free(inside);
    seen_region_scope_exit(region);

    int64_t reclaimed_before = seen_link_reclaimed_bytes();
    for (int j = 3; j <= 7; j++) {
        int64_t retired_before = seen_link_retired_count();
        void* slot = objects[j];
        for (;;) {
            seen_link_free(slot);
            if (seen_link_retired_count() != retired_before) break;
            slot = seen_link_alloc(size);
            CHECK(slot == objects[j]);
        }
    }
    CHECK(seen_link_reclaimed_bytes() == reclaimed_before + 4096);
    CHECK(seen_memory_used_bytes() == used_before + 7 * stride);
    CHECK(seen_memory_used_bytes() + seen_memory_reserved_bytes() ==
        total_before + (256 << 10) - 4096);
    for (int i = 0; i < 12; i++) {
        if (i < 3 || i > 7) seen_link_free(objects[i]);
    }
    CHECK(seen_memory_used_bytes() == used_before);
}

int main(int argc, char** argv) {
    seen_runtime_init(argc, argv);
    test_pool_and_malloc_routing();
    test_array_routing();
    test_bulk_release_and_unwind();
    test_container_routing();
    test_link_budget();
    CHECK(child_panics(exit_wrong_order, "is not the innermost live routed region"));
    test_region_handles();
    printf("PASS: seen region routing contract (%d checks)\n", checks_run);
    return 0;
}
