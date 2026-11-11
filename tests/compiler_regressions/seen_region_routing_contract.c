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

// --- link segments and the memory budget -----------------------------------

// Link segments are charged to the Seen memory budget when mapped and a
// reclaimed unit is credited back exactly.
static void test_link_budget(void) {
    const int64_t size = 1016;                      // stride 1024, fresh class
    seen_link_free(seen_link_alloc(8));             // create this thread's heap
    int64_t used_before = seen_memory_used_bytes();
    void* objects[12];
    for (int i = 0; i < 12; i++) objects[i] = seen_link_alloc(size);
    CHECK(seen_memory_used_bytes() == used_before + (256 << 10));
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
    CHECK(seen_memory_used_bytes() == used_before + (256 << 10) - 4096);
    for (int i = 0; i < 12; i++) {
        if (i < 3 || i > 7) seen_link_free(objects[i]);
    }
}

int main(int argc, char** argv) {
    seen_runtime_init(argc, argv);
    test_pool_and_malloc_routing();
    test_array_routing();
    test_bulk_release_and_unwind();
    test_link_budget();
    CHECK(child_panics(exit_wrong_order, "is not the innermost live routed region"));
    test_region_handles();
    printf("PASS: seen region routing contract (%d checks)\n", checks_run);
    return 0;
}
