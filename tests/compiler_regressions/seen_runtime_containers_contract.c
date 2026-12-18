// Contract test for the contiguous StringBuilder, backward-shift HashMap
// removal and the slab pool that returns memory, built against the whole
// runtime (seen_runtime.c + seen_region.c) with -fsanitize=address and
// -fsanitize=undefined by
// tests/misc_root_tests/seen_runtime_containers_contract.sh.

#include "seen_runtime.h"
#include "seen_link.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pthread.h>

void* seen_pool_alloc(int64_t size);
void seen_pool_free(void* ptr, int64_t size);
void seen_arr_free(SeenArray* arr);
void seen_checked_free(void* pointer, int64_t size);
int64_t seen_allocation_observer_install(void* context, uint64_t entry);
int64_t seen_allocation_observer_remove(void* context);
void seen_aligned_buffer_free(void* ptr, int64_t size, int64_t alignment);
void seen_memory_release_bytes(int64_t size);
SeenArray* seen_arr_new_filled_i64(int64_t count, int64_t value);
void seen_arr_push_i64(SeenArray* arr, int64_t value);
int64_t seen_memory_reserved_bytes(void);

void* HashMap_new(void);
void* HashMap_new_with_capacity(int64_t capacity);
bool HashMap_insert(void* map, int64_t key, int64_t value);
int64_t HashMap_getOrDefault(void* map, int64_t key, int64_t fallback);
bool HashMap_containsKey(void* map, int64_t key);
int64_t HashMap_removeOrDefault(void* map, int64_t key, int64_t fallback);
int64_t HashMap_size(void* map);
void HashMap_clear(void* map);
void HashMap_setDropCallbacks(void* map, void (*drop_key)(int64_t),
    void (*drop_value)(int64_t));
void* HashMap_new_str(void);
bool HashMap_insert_str(void* map, SeenString key, int64_t value);
int64_t HashMap_getOrDefault_str(void* map, SeenString key, int64_t fallback);
int64_t HashMap_removeOrDefault_str(void* map, SeenString key, int64_t fallback);
int64_t HashMap_size_str(void* map);
void* HashMap_new_str_str(void);
bool HashMap_insert_str_str(void* map, SeenString key, SeenString value);
SeenString HashMap_removeOrDefault_str_str(void* map, SeenString key, SeenString fallback);
void* HashMap_new_int_str(void);
bool HashMap_insert_int_str(void* map, int64_t key, SeenString value);
SeenString HashMap_removeOrDefault_int_str(void* map, int64_t key, SeenString fallback);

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

static SeenString str(const char* text) {
    SeenString result = { (int64_t)strlen(text), (char*)(uintptr_t)text };
    return result;
}

static int str_is(SeenString value, const char* expected) {
    size_t length = strlen(expected);
    return value.len == (int64_t)length &&
        (length == 0 || memcmp(value.data, expected, length) == 0);
}

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
static uint64_t rng(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

static void destroy_builder(StringBuilder* sb) {
    seen_sb_free(sb);
}

// --- StringBuilder ---------------------------------------------------------

static void test_builder_contents(void) {
    int64_t used_before = seen_memory_used_bytes();
    StringBuilder* sb = (StringBuilder*)StringBuilder_new();
    CHECK(StringBuilder_length(sb) == 0);
    CHECK(sb->parts != NULL && sb->parts->element_size == 1);
    SeenString empty = StringBuilder_toString(sb);
    CHECK(empty.len == 0 && empty.data[0] == 0);
    seen_string_release_owned(empty);
    CHECK(seen_sb_view(sb->parts).len == 0);

    StringBuilder_append(sb, str("abc"));
    StringBuilder_append(sb, str(""));
    StringBuilder_appendInt(sb, 0);
    StringBuilder_appendInt(sb, -7);
    StringBuilder_appendInt(sb, 1234567890123ll);
    StringBuilder_appendInt(sb, INT64_MAX);
    StringBuilder_appendInt(sb, INT64_MIN);
    StringBuilder_appendFloat(sb, 3.5);
    StringBuilder_appendFloat(sb, -0.125);
    StringBuilder_appendFloat(sb, 0.0);
    StringBuilder_appendFloat(sb, 123456.9999996);
    StringBuilder_appendChar(sb, 'x');
    StringBuilder_appendChar(sb, 0xE9);      // 2 bytes
    StringBuilder_appendChar(sb, 0x20AC);    // 3 bytes
    StringBuilder_appendChar(sb, 0x1F600);   // 4 bytes
    const char* expected =
        "abc0-712345678901239223372036854775807-9223372036854775808"
        "3.500000-0.1250000.000000123456.999999x\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
    SeenString view = seen_sb_view(sb->parts);
    CHECK(str_is(view, expected));
    CHECK(view.data[view.len] == 0);
    CHECK(view.data == (char*)sb->parts->data + 32);
    CHECK(StringBuilder_length(sb) == (int64_t)strlen(expected));
    CHECK(sb->totalLength == sb->parts->len);

    // toString is an independent copy.
    SeenString copy = StringBuilder_toString(sb);
    CHECK(str_is(copy, expected) && copy.data != view.data && copy.data[copy.len] == 0);
    seen_sb_set_byte(sb->parts, 0, 'A');
    CHECK(copy.data[0] == 'a');
    CHECK(seen_sb_byte_at(sb->parts, 0) == 'A');
    CHECK(seen_sb_byte_at(sb->parts, view.len - 1) == 0x80);
    seen_string_release_owned(copy);

    CHECK(seen_sb_contains(sb->parts, str("x\xC3\xA9")));
    CHECK(!seen_sb_contains(sb->parts, str("abc")));
    CHECK(seen_sb_index_of(sb->parts, str("bc0"), 0) == 1);
    CHECK(seen_sb_index_of(sb->parts, str("bc0"), 2) == -1);

    // truncate and clear keep the capacity; the buffer is reused.
    int64_t capacity = seen_sb_capacity(sb->parts);
    void* data = sb->parts->data;
    sb->totalLength = seen_sb_truncate(sb->parts, 3);
    CHECK(str_is(seen_sb_view(sb->parts), "Abc"));
    sb->totalLength = seen_sb_append_byte(sb->parts, '!');
    sb->totalLength = seen_sb_append_slice(sb->parts, str("0123456789"), 2, 5);
    sb->totalLength = seen_sb_append_slice(sb->parts, str("0123456789"), 8, 99);
    sb->totalLength = seen_sb_append_slice(sb->parts, str("0123456789"), 5, 5);
    CHECK(str_is(seen_sb_view(sb->parts), "Abc!23489"));
    CHECK(StringBuilder_length(sb) == 9);
    StringBuilder_clear_impl(sb);
    CHECK(StringBuilder_length(sb) == 0 && sb->parts->len == 0);
    CHECK(seen_sb_capacity(sb->parts) == capacity && sb->parts->data == data);

    seen_sb_reserve(sb->parts, 100000);
    CHECK(seen_sb_capacity(sb->parts) >= 100000);
    StringBuilder_append(sb, str("keep"));
    seen_sb_shrink(sb->parts);
    CHECK(seen_sb_capacity(sb->parts) < 128);
    CHECK(str_is(seen_sb_view(sb->parts), "keep"));

    destroy_builder(sb);
    CHECK(seen_memory_used_bytes() == used_before);
}

// The 8-byte word in front of the bytes a view points at holds the
// value-string non-owning marker INT64_MIN + 2, through growth, shrinking,
// clearing and conversion of old part arrays; the bytes stay 32-byte aligned.
static int view_is_marked(StringBuilder* sb) {
    SeenString view = seen_sb_view(sb->parts);
    if (view.len == 0) return 1;
    int64_t header;
    memcpy(&header, view.data - 8, sizeof(header));
    return header == INT64_MIN + 2 && ((uintptr_t)view.data & 31) == 0;
}

static void test_builder_view_marker(void) {
    int64_t used_before = seen_memory_used_bytes();
    StringBuilder* sb = (StringBuilder*)StringBuilder_new();
    StringBuilder_append(sb, str("x"));
    CHECK(view_is_marked(sb));
    for (int i = 0; i < 5000; i++) {
        StringBuilder_appendInt(sb, i);
        if (i % 97 == 0) CHECK(view_is_marked(sb));
    }
    CHECK(view_is_marked(sb));
    StringBuilder_clear_impl(sb);
    StringBuilder_append(sb, str("again"));
    CHECK(view_is_marked(sb));
    seen_sb_shrink(sb->parts);
    CHECK(view_is_marked(sb) && str_is(seen_sb_view(sb->parts), "again"));
    // The runtime entry compiled code calls for view() returns the same
    // in-place, marked bytes.
    SeenString entry = StringBuilder_view(sb);
    CHECK(entry.data == seen_sb_view(sb->parts).data && str_is(entry, "again"));
    destroy_builder(sb);

    StringBuilder* literal = (StringBuilder*)seen_pool_alloc(sizeof(StringBuilder));
    literal->parts = seen_arr_new_str_ptr();
    literal->totalLength = 0;
    seen_arr_push_str_fast(literal->parts, str("old"));
    seen_arr_push_str_fast(literal->parts, str("-parts"));
    CHECK(view_is_marked(literal) && str_is(seen_sb_view(literal->parts), "old-parts"));
    StringBuilder_append(literal, str("!"));
    CHECK(view_is_marked(literal));
    destroy_builder(literal);
    CHECK(seen_memory_used_bytes() == used_before);
}

static void test_builder_growth_and_reuse(void) {
    int64_t used_before = seen_memory_used_bytes();
    StringBuilder* sb = (StringBuilder*)StringBuilder_new();
    // Growth: every byte survives each reallocation.
    size_t total = 0;
    for (int i = 0; i < 20000; i++) {
        StringBuilder_append(sb, str("line "));
        StringBuilder_appendInt(sb, i);
        StringBuilder_appendChar(sb, '\n');
    }
    SeenString view = seen_sb_view(sb->parts);
    const char* cursor = view.data;
    for (int i = 0; i < 20000; i++) {
        char expected[32];
        int length = snprintf(expected, sizeof(expected), "line %d\n", i);
        CHECK(memcmp(cursor, expected, (size_t)length) == 0);
        cursor += length;
        total += (size_t)length;
    }
    CHECK(view.len == (int64_t)total);
    // Amortised doubling: capacity stays within a factor of two of the length.
    CHECK(seen_sb_capacity(sb->parts) < 2 * view.len + 64);

    // Appending a builder to itself across a reallocation.
    StringBuilder_clear_impl(sb);
    seen_sb_shrink(sb->parts);
    StringBuilder_append(sb, str("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abc"));
    for (int i = 0; i < 6; i++) StringBuilder_append(sb, seen_sb_view(sb->parts));
    CHECK(StringBuilder_length(sb) == 61 * 64);
    view = seen_sb_view(sb->parts);
    for (int i = 0; i < 64; i++) {
        CHECK(memcmp(view.data + 61 * i, view.data, 61) == 0);
    }

    // A reused builder allocates nothing once it has reached its working
    // size: the budget does not move over a million clear/append rounds.
    StringBuilder_clear_impl(sb);
    int64_t used_steady = seen_memory_used_bytes();
    int64_t checksum = 0;
    for (int i = 0; i < 1000000; i++) {
        StringBuilder_clear_impl(sb);
        StringBuilder_append(sb, str("{\"id\":"));
        StringBuilder_appendInt(sb, i);
        StringBuilder_append(sb, str(",\"value\":"));
        StringBuilder_appendFloat(sb, (double)i * 0.125);
        StringBuilder_append(sb, str("}"));
        SeenString now = seen_sb_view(sb->parts);
        checksum += now.len + now.data[i % now.len];
    }
    CHECK(checksum > 0);
    CHECK(seen_memory_used_bytes() == used_steady);

    destroy_builder(sb);
    CHECK(seen_memory_used_bytes() == used_before);
}

static void test_builder_legacy_parts(void) {
    int64_t used_before = seen_memory_used_bytes();
    // A builder made from a class literal: `parts` is an array of strings.
    StringBuilder* literal = (StringBuilder*)seen_pool_alloc(sizeof(StringBuilder));
    literal->parts = seen_arr_new_str_ptr();
    literal->totalLength = 0;
    StringBuilder_append(literal, str("q"));
    StringBuilder_appendInt(literal, 7);
    CHECK(literal->parts->element_size == 1);
    CHECK(str_is(seen_sb_view(literal->parts), "q7"));
    destroy_builder(literal);

    // Parts pushed by older code are flattened on first use.
    StringBuilder* old = (StringBuilder*)seen_pool_alloc(sizeof(StringBuilder));
    old->parts = seen_arr_new_str_ptr();
    old->totalLength = 0;
    seen_arr_push_str_fast(old->parts, str("alpha"));
    seen_arr_push_str_fast(old->parts, str(""));
    seen_arr_push_str_fast(old->parts, str("-beta"));
    SeenString flat = seen_string_builder_flatten_owned(old->parts, 0);
    CHECK(str_is(flat, "alpha-beta"));
    seen_string_release_owned(flat);
    StringBuilder_append(old, str("!"));
    CHECK(str_is(seen_sb_view(old->parts), "alpha-beta!"));
    CHECK(StringBuilder_length(old) == 11);
    flat = seen_string_builder_flatten_owned(old->parts, 0);
    CHECK(str_is(flat, "alpha-beta!"));
    seen_string_release_owned(flat);
    SeenString plain = seen_string_builder_flatten(old->parts, 0);
    CHECK(str_is(plain, "alpha-beta!"));
    seen_checked_free(plain.data, plain.len + 1);
    StringBuilder_clear_impl(old);
    CHECK(StringBuilder_length(old) == 0);
    destroy_builder(old);

    // clear() on a never-used literal builder.
    StringBuilder* cleared = (StringBuilder*)seen_pool_alloc(sizeof(StringBuilder));
    cleared->parts = seen_arr_new_str_ptr();
    cleared->totalLength = 0;
    StringBuilder_clear_impl(cleared);
    CHECK(cleared->parts->element_size == 1 && cleared->parts->len == 0);
    SeenString nothing = seen_string_builder_flatten_owned(cleared->parts, 0);
    CHECK(nothing.len == 0);
    seen_string_release_owned(nothing);
    destroy_builder(cleared);
    CHECK(seen_memory_used_bytes() == used_before);
}

// Real dynamic String counts and detached fields, in both runtime modes.
static void test_builder_owner_lifetime(void) {
    int32_t saved_mode = seen_string_rc_mode;
    seen_sb_free(NULL);
    for (int mode = 0; mode != 2; ++mode) {
        seen_string_rc_mode = mode;
        int64_t baseline = seen_memory_used_bytes();
        for (int round = 0; round != 50; ++round) {
            SeenString original = seen_string_clone_owned(str("dynamic legacy part"));
            StringBuilder* sb = (StringBuilder*)seen_pool_alloc(sizeof(StringBuilder));
            sb->parts = seen_arr_new_str_ptr();
            sb->totalLength = 0;
            seen_arr_push_str(sb->parts, original);
            if (round & 1) {
                // Adoption releases the old stored String count, but not the
                // caller's original count, before switching to byte storage.
                StringBuilder_append(sb, str("!"));
                CHECK(str_is(seen_sb_view(sb->parts), "dynamic legacy part!"));
            }
            if (round & 2) seen_sb_free_owned((int64_t)(intptr_t)sb);
            else seen_sb_free(sb);
            CHECK(str_is(original, "dynamic legacy part"));
            seen_string_release_owned(original);
            sb = (StringBuilder*)StringBuilder_new();
            seen_arr_free(sb->parts);
            sb->parts = NULL; // D5 explicit field destruction already detached it.
            seen_sb_free(sb);
            CHECK(seen_memory_used_bytes() == baseline);
        }
        void* region = seen_region_scope_enter(0, 0);
        StringBuilder* regional = (StringBuilder*)StringBuilder_new();
        StringBuilder_append(regional, str("regional"));
        seen_sb_free(regional);
        // Regional aliases remain valid until region exit; cleanup is deferred.
        CHECK(str_is(seen_sb_view(regional->parts), "regional"));
        StringBuilder_append(regional, str(" alias"));
        seen_sb_free(regional); // One region callback for both aliases.
        seen_region_scope_exit(region);
        CHECK(seen_memory_used_bytes() == baseline);
    }
    seen_string_rc_mode = saved_mode;
}

static void test_builder_line_scan(void) {
    StringBuilder* sb = (StringBuilder*)StringBuilder_new();
    StringBuilder_append(sb, str("declare i64 @alpha(i64) nounwind\n"));
    StringBuilder_append(sb, str("define i64 @beta("));
    StringBuilder_append(sb, str("i64 %x) {\n"));
    StringBuilder_append(sb, str("  %r = call i64 @gamma(i64 %x)\n  ret i64 %r\n}\n"));
    StringBuilder_append(sb, str("; trailing @delta( without newline"));
    SeenString either = str("declare \ndefine ");
    CHECK(seen_sb_line_contains(sb->parts, str("@alpha("), either));
    CHECK(seen_sb_line_contains(sb->parts, str("@beta("), either));
    CHECK(seen_sb_line_contains(sb->parts, str("@beta("), str("define ")));
    CHECK(!seen_sb_line_contains(sb->parts, str("@beta("), str("declare ")));
    CHECK(!seen_sb_line_contains(sb->parts, str("@gamma("), either));
    CHECK(!seen_sb_line_contains(sb->parts, str("@delta("), either));
    CHECK(seen_sb_line_contains(sb->parts, str("@delta("), str("\n\ntrailing")));
    CHECK(!seen_sb_line_contains(sb->parts, str("@missing("), either));
    CHECK(!seen_sb_line_contains(sb->parts, str(""), either));
    CHECK(!seen_sb_line_contains(sb->parts, str("@alpha("), str("")));
    destroy_builder(sb);
}

static void builder_index_out_of_bounds(void) {
    StringBuilder* sb = (StringBuilder*)StringBuilder_new();
    StringBuilder_append(sb, str("abc"));
    (void)seen_sb_byte_at(sb->parts, 3);
}

static void builder_store_out_of_bounds(void) {
    StringBuilder* sb = (StringBuilder*)StringBuilder_new();
    StringBuilder_append(sb, str("abc"));
    seen_sb_set_byte(sb->parts, -1, 0);
}

static void test_builder_file(const char* directory) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/builder.out", directory);
    StringBuilder* sb = (StringBuilder*)StringBuilder_new();
    for (int i = 0; i < 3000; i++) StringBuilder_append(sb, str("0123456789\n"));
    CHECK(StringBuilder_writeToFile_impl(sb, str(path)));
    FILE* file = fopen(path, "rb");
    CHECK(file != NULL);
    char* read_back = (char*)malloc(40000);
    size_t got = fread(read_back, 1, 40000, file);
    fclose(file);
    CHECK(got == 33000);
    CHECK(memcmp(read_back, seen_sb_view(sb->parts).data, got) == 0);
    free(read_back);
    remove(path);
    destroy_builder(sb);
}

// --- HashMap ---------------------------------------------------------------

// Bounded cache under insert/remove churn: the table must not grow, and the
// budget must not move, once the working size has been reached.
static void test_map_steady_state(void) {
    int64_t used_before = seen_memory_used_bytes();
    enum { CAP = 5000, STEPS = 2000000 };
    void* map = HashMap_new_with_capacity(CAP);
    int64_t* ring = (int64_t*)calloc(CAP, sizeof(int64_t));
    int64_t head = 0, count = 0, used_steady = 0;
    for (int64_t step = 0; step < STEPS; step++) {
        int64_t key = (step * 2654435761ll) % 1099511627776ll + 1;
        if (count == CAP) {
            int64_t old = HashMap_removeOrDefault(map, ring[head], -1);
            CHECK(old == ring[head] * 3);
        } else {
            count++;
        }
        CHECK(HashMap_insert(map, key, key * 3));
        ring[head] = key;
        head = (head + 1) % CAP;
        int64_t probe = ring[rng() % (uint64_t)count];
        CHECK(HashMap_getOrDefault(map, probe, -1) == probe * 3);
        if (step == 4 * CAP) used_steady = seen_memory_used_bytes();
        if (step > 4 * CAP && step % 100000 == 0) {
            CHECK(seen_memory_used_bytes() == used_steady);
        }
    }
    CHECK(HashMap_size(map) == CAP);
    CHECK(seen_memory_used_bytes() == used_steady);
    // The table was sized once for CAP live entries (two 8-byte arrays and a
    // state byte per slot, at most 2 * CAP / 0.7 slots rounded up to 16384).
    // The states allocation also includes two private 8-byte drop callbacks.
    CHECK(used_steady - used_before <= 48 + 16 + 16384 * 17);
    for (int64_t i = 0; i < CAP; i++) {
        CHECK(HashMap_removeOrDefault(map, ring[i], -1) == ring[i] * 3);
    }
    CHECK(HashMap_size(map) == 0);
    free(ring);
    // Releasing the header (what compiled map.free() does) releases the table.
    seen_pool_free(map, 48);
    CHECK(seen_memory_used_bytes() == used_before);
}

// HashMap(n) holds n entries without growing: filling a presized map never
// rehashes, and only the entry past n grows the table (0.24 WP-5).
static void test_map_presized_never_rehashes(void) {
    static const int64_t sizes[] = {1, 11, 12, 1000, 5735, 100000};
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        int64_t n = sizes[s];
        int64_t used_before = seen_memory_used_bytes();
        void* map = HashMap_new_with_capacity(n);
        int64_t used_sized = seen_memory_used_bytes();
        for (int64_t i = 0; i < n; i++) {
            CHECK(HashMap_insert(map, (i * 2654435761ll) % 1099511627776ll, i));
            CHECK(seen_memory_used_bytes() == used_sized);
        }
        CHECK(HashMap_size(map) == n);
        for (int64_t i = 0; i < n; i++) {
            CHECK(HashMap_getOrDefault(map,
                (i * 2654435761ll) % 1099511627776ll, -1) == i);
        }
        // Re-inserting a present key replaces in place, never grows.
        CHECK(!HashMap_insert(map, 0, -7));
        CHECK(HashMap_getOrDefault(map, 0, -1) == -7);
        CHECK(seen_memory_used_bytes() == used_sized);
        // Keep inserting: the table must grow once its load limit is hit.
        int64_t extra = 0;
        while (seen_memory_used_bytes() == used_sized) {
            CHECK(extra < n + 32);
            CHECK(HashMap_insert(map, -1 - extra, extra));
            extra++;
        }
        CHECK(HashMap_size(map) == n + extra);
        for (int64_t i = 0; i < extra; i++) {
            CHECK(HashMap_getOrDefault(map, -1 - i, -1) == i);
        }
        seen_pool_free(map, 48);
        CHECK(seen_memory_used_bytes() == used_before);
    }
}

static int64_t map_drops;
static void map_count_drop(int64_t value) { (void)value; map_drops++; }

// Clearing a word map empties every slot (the fast path skips the slot visit)
// and keeps the table; a map with drop callbacks still drops each entry.
static void test_map_clear(void) {
    int64_t used_before = seen_memory_used_bytes();
    void* map = HashMap_new_with_capacity(4000);
    int64_t used_sized = seen_memory_used_bytes();
    for (int round = 0; round < 3; round++) {
        for (int64_t i = 0; i < 4000; i++) {
            CHECK(HashMap_insert(map, i * 7 + round, i + round));
        }
        CHECK(HashMap_size(map) == 4000);
        HashMap_clear(map);
        CHECK(HashMap_size(map) == 0);
        for (int64_t i = 0; i < 4000; i++) {
            CHECK(!HashMap_containsKey(map, i * 7 + round));
            CHECK(HashMap_getOrDefault(map, i * 7 + round, -1) == -1);
        }
        CHECK(seen_memory_used_bytes() == used_sized);
    }
    seen_pool_free(map, 48);
    CHECK(seen_memory_used_bytes() == used_before);

    void* owned = HashMap_new();
    HashMap_setDropCallbacks(owned, NULL, map_count_drop);
    for (int64_t i = 1; i <= 500; i++) CHECK(HashMap_insert(owned, i, i));
    map_drops = 0;
    HashMap_clear(owned);
    CHECK(map_drops == 500);
    CHECK(HashMap_size(owned) == 0);
    CHECK(HashMap_getOrDefault(owned, 1, -1) == -1);
    seen_pool_free(owned, 48);
    CHECK(seen_memory_used_bytes() == used_before);
}

// Random operations against a direct-indexed model, on a key range small
// enough to keep probe runs long and wrapping around the table end.
static void test_map_model(void) {
    int64_t used_before = seen_memory_used_bytes();
    enum { KEYS = 3000 };
    static int64_t model[KEYS];
    static char present[KEYS];
    memset(present, 0, sizeof(present));
    void* map = HashMap_new();
    int64_t live = 0;
    for (int step = 0; step < 600000; step++) {
        int64_t key = (int64_t)(rng() % KEYS);
        // Spread the keys so that they do not hash in insertion order.
        int64_t stored = key * 0x10001 - 7;
        uint64_t action = rng() % 10;
        if (action < 4) {
            int64_t value = (int64_t)rng();
            bool inserted = HashMap_insert(map, stored, value);
            CHECK(inserted == !present[key]);
            if (!present[key]) live++;
            present[key] = 1;
            model[key] = value;
        } else if (action < 8) {
            int64_t removed = HashMap_removeOrDefault(map, stored, -99);
            CHECK(removed == (present[key] ? model[key] : -99));
            if (present[key]) live--;
            present[key] = 0;
        } else {
            CHECK(HashMap_containsKey(map, stored) == (present[key] != 0));
            CHECK(HashMap_getOrDefault(map, stored, -99) ==
                  (present[key] ? model[key] : -99));
        }
        CHECK(HashMap_size(map) == live);
    }
    for (int64_t key = 0; key < KEYS; key++) {
        CHECK(HashMap_getOrDefault(map, key * 0x10001 - 7, -99) ==
              (present[key] ? model[key] : -99));
    }
    seen_pool_free(map, 48);
    CHECK(seen_memory_used_bytes() == used_before);
}

static void test_map_string_keys(void) {
    int64_t used_before = seen_memory_used_bytes();
    enum { KEYS = 700 };
    static char names[KEYS][16];
    static char present[KEYS];
    static int64_t model[KEYS];
    memset(present, 0, sizeof(present));
    for (int i = 0; i < KEYS; i++) snprintf(names[i], sizeof(names[i]), "key-%d", i * 7919);
    void* map = HashMap_new_str();
    int64_t live = 0;
    for (int step = 0; step < 200000; step++) {
        int key = (int)(rng() % KEYS);
        uint64_t action = rng() % 10;
        if (action < 4) {
            int64_t value = (int64_t)(rng() >> 1);
            CHECK(HashMap_insert_str(map, str(names[key]), value) == !present[key]);
            if (!present[key]) live++;
            present[key] = 1;
            model[key] = value;
        } else if (action < 8) {
            CHECK(HashMap_removeOrDefault_str(map, str(names[key]), -99) ==
                  (present[key] ? model[key] : -99));
            if (present[key]) live--;
            present[key] = 0;
        } else {
            CHECK(HashMap_getOrDefault_str(map, str(names[key]), -99) ==
                  (present[key] ? model[key] : -99));
        }
        CHECK(HashMap_size_str(map) == live);
    }
    seen_pool_free(map, 48);

    // The two string-valued kinds release their wider tables as well.
    void* str_str = HashMap_new_str_str();
    void* int_str = HashMap_new_int_str();
    for (int i = 0; i < KEYS; i++) {
        CHECK(HashMap_insert_str_str(str_str, str(names[i]), str(names[KEYS - 1 - i])));
        CHECK(HashMap_insert_int_str(int_str, i * 131, str(names[i])));
    }
    for (int i = 0; i < KEYS; i += 2) {
        SeenString a = HashMap_removeOrDefault_str_str(str_str, str(names[i]), str("?"));
        CHECK(str_is(a, names[KEYS - 1 - i]));
        SeenString b = HashMap_removeOrDefault_int_str(int_str, i * 131, str("?"));
        CHECK(str_is(b, names[i]));
    }
    for (int i = 1; i < KEYS; i += 2) {
        SeenString a = HashMap_removeOrDefault_str_str(str_str, str(names[i]), str("?"));
        CHECK(str_is(a, names[KEYS - 1 - i]));
        SeenString b = HashMap_removeOrDefault_int_str(int_str, i * 131, str("?"));
        CHECK(str_is(b, names[i]));
    }
    seen_pool_free(str_str, 48);
    seen_pool_free(int_str, 48);
    CHECK(seen_memory_used_bytes() == used_before);
}

// --- pool ------------------------------------------------------------------

// Everything allocated is distinct, correctly aligned and keeps its contents;
// once everything is released almost all slabs go back to the system.
static void test_pool_returns_memory(void) {
    int64_t used_before = seen_memory_used_bytes();
    // Everything charged to the budget: live bytes plus slab reserve.
    int64_t charged_before = used_before + seen_memory_reserved_bytes();
    enum { COUNT = 2000000 };
    void** objects = (void**)malloc(sizeof(void*) * COUNT);
    static const int sizes[] = { 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 1, 97, 256 };
    for (int i = 0; i < COUNT; i++) {
        int size = sizes[i % 13];
        unsigned char* object = (unsigned char*)seen_pool_alloc(size);
        CHECK(object != NULL);
        if (size >= 16 && size % 16 == 0) CHECK(((uintptr_t)object & 15) == 0);
        CHECK(((uintptr_t)object & 7) == 0);
        memset(object, i & 255, (size_t)size);
        objects[i] = object;
    }
    int64_t used_full = seen_memory_used_bytes();
    int64_t charged_full = used_full + seen_memory_reserved_bytes();
    CHECK(used_full > used_before + 100 * 1000 * 1000);
    for (int i = 0; i < COUNT; i++) {
        int size = sizes[i % 13];
        unsigned char* object = (unsigned char*)objects[i];
        CHECK(object[0] == (unsigned char)(i & 255));
        CHECK(object[size - 1] == (unsigned char)(i & 255));
    }
    // Release in a scattered order.
    for (int i = COUNT - 1; i > 0; i--) {
        int j = (int)(rng() % (uint64_t)(i + 1));
        void* swap = objects[i];
        int size_i = sizes[i % 13], size_j = sizes[j % 13];
        // Keep each pointer with its own size: swap only within one class.
        if (size_i == size_j) {
            objects[i] = objects[j];
            objects[j] = swap;
        }
    }
    for (int i = 0; i < COUNT; i++) seen_pool_free(objects[i], sizes[i % 13]);
    CHECK(seen_memory_used_bytes() == used_before);
    // At most the small cache plus one retained slab per size class remains.
    int64_t charged_after = used_before + seen_memory_reserved_bytes();
    CHECK(charged_after <= charged_before + 16 * (1 << 20));
    CHECK(charged_full - charged_after > 70 * 1000 * 1000);

    // The retained slabs are reused: a second round reserves no more than
    // the first one did.
    for (int i = 0; i < COUNT; i++) objects[i] = seen_pool_alloc(sizes[i % 13]);
    CHECK(seen_memory_reserved_bytes() + seen_memory_used_bytes() <= charged_full);
    for (int i = 0; i < COUNT; i++) seen_pool_free(objects[i], sizes[i % 13]);
    CHECK(seen_memory_used_bytes() == used_before);

    // Release in allocation order (a structure torn down front to back), and
    // in reverse: the slabs go back to the system either way.
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < COUNT; i++) objects[i] = seen_pool_alloc(32);
        int64_t charged_built = seen_memory_used_bytes() + seen_memory_reserved_bytes();
        if (round == 0) {
            for (int i = 0; i < COUNT; i++) seen_pool_free(objects[i], 32);
        } else {
            for (int i = COUNT - 1; i >= 0; i--) seen_pool_free(objects[i], 32);
        }
        int64_t charged_torn = seen_memory_used_bytes() + seen_memory_reserved_bytes();
        CHECK(charged_built - charged_torn > 50 * 1000 * 1000);
        CHECK(charged_torn <= charged_before + 16 * (1 << 20));
    }
    free(objects);
}

// Classes with vector fields are laid out with 16-byte alignment and rely on
// the pool returning 16-byte-aligned slots for every size that is a multiple
// of 16. Odd-sized requests in between, slab reuse across classes (the cache
// of whole slabs) and the free-list path must all keep that.
static void test_pool_alignment(void) {
    int64_t used_before = seen_memory_used_bytes();
    enum { ROUNDS = 3, COUNT = 60000 };
    static void* aligned_objects[COUNT];
    static int aligned_sizes[COUNT];
    static void* odd_objects[COUNT];
    static int odd_sizes[COUNT];
    static const int odd[] = { 1, 7, 13, 24, 40, 56, 72, 88, 100, 120, 200, 250 };
    for (int round = 0; round < ROUNDS; round++) {
        for (int i = 0; i < COUNT; i++) {
            int odd_size = odd[(i + round) % 12];
            odd_objects[i] = seen_pool_alloc(odd_size);
            odd_sizes[i] = odd_size;
            memset(odd_objects[i], 0x5a, (size_t)odd_size);
            // 48 and 64 bytes most of the time, every other multiple of 16
            // up to 256 now and then.
            int size = (i % 3 == 0) ? 48 : (i % 3 == 1) ? 64 : 16 * (1 + (int)(rng() % 16));
            unsigned char* object = (unsigned char*)seen_pool_alloc(size);
            CHECK(((uintptr_t)object & 15) == 0);
            memset(object, 0xa5, (size_t)size);
            aligned_objects[i] = object;
            aligned_sizes[i] = size;
            // Release some at once so the free lists hand slots back out.
            if (i % 5 == 4) {
                seen_pool_free(odd_objects[i - 1], odd_sizes[i - 1]);
                odd_objects[i - 1] = NULL;
                seen_pool_free(aligned_objects[i - 2], aligned_sizes[i - 2]);
                aligned_objects[i - 2] = seen_pool_alloc(aligned_sizes[i - 2]);
                CHECK(((uintptr_t)aligned_objects[i - 2] & 15) == 0);
            }
        }
        for (int i = 0; i < COUNT; i++) {
            if (odd_objects[i]) seen_pool_free(odd_objects[i], odd_sizes[i]);
            seen_pool_free(aligned_objects[i], aligned_sizes[i]);
        }
        CHECK(seen_memory_used_bytes() == used_before);
    }
}

// Interleaved allocate/release with live contents checked at every release.
static void test_pool_churn(void) {
    int64_t used_before = seen_memory_used_bytes();
    enum { LIVE = 30000 };
    static unsigned char* live[LIVE];
    static int live_size[LIVE];
    memset(live, 0, sizeof(live));
    for (int step = 0; step < 3000000; step++) {
        int slot = (int)(rng() % LIVE);
        if (live[slot]) {
            int size = live_size[slot];
            CHECK(live[slot][0] == (unsigned char)(slot & 255));
            CHECK(live[slot][size - 1] == (unsigned char)(slot & 255));
            seen_pool_free(live[slot], size);
            live[slot] = NULL;
        } else {
            int size = 1 + (int)(rng() % 300);
            live[slot] = (unsigned char*)seen_pool_alloc(size);
            live_size[slot] = size;
            memset(live[slot], slot & 255, (size_t)size);
        }
    }
    for (int slot = 0; slot < LIVE; slot++) {
        if (live[slot]) seen_pool_free(live[slot], live_size[slot]);
    }
    CHECK(seen_memory_used_bytes() == used_before);

    // Larger requests and foreign blocks still go through malloc and free.
    void* edge = seen_pool_alloc(256);
    void* past = seen_pool_alloc(257);
    memset(edge, 2, 256);
    memset(past, 3, 257);
    seen_pool_free(edge, 256);
    seen_pool_free(past, 257);
    void* big = seen_pool_alloc(4096);
    memset(big, 1, 4096);
    seen_pool_free(big, 4096);
    seen_pool_free(NULL, 16);
    CHECK(seen_memory_used_bytes() == used_before);
}

// Once the process has a second thread the pool takes its transaction again:
// concurrent allocate/release from several threads keeps every slot private.
static void* pool_thread_body(void* argument) {
    uintptr_t tag = (uintptr_t)argument;
    enum { LIVE = 2000 };
    unsigned char* live[LIVE] = { 0 };
    uint64_t state = 0x9E3779B97F4A7C15ull ^ (tag * 0x100000001B3ull);
    for (int step = 0; step < 400000; step++) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        int slot = (int)(state % LIVE);
        if (live[slot]) {
            if (live[slot][0] != (unsigned char)tag || live[slot][31] != (unsigned char)tag)
                return (void*)1;
            seen_pool_free(live[slot], 32);
            live[slot] = NULL;
        } else {
            live[slot] = (unsigned char*)seen_pool_alloc(32);
            memset(live[slot], (int)tag, 32);
        }
    }
    for (int slot = 0; slot < LIVE; slot++) {
        if (live[slot]) seen_pool_free(live[slot], 32);
    }
    return NULL;
}

static void test_pool_threads(void) {
    int64_t used_before = seen_memory_used_bytes();
    pthread_t threads[4];
    for (uintptr_t t = 0; t < 4; t++) {
        CHECK(pthread_create(&threads[t], NULL, pool_thread_body, (void*)(t + 1)) == 0);
    }
    for (int t = 0; t < 4; t++) {
        void* result = (void*)1;
        CHECK(pthread_join(threads[t], &result) == 0);
        CHECK(result == NULL);
    }
    CHECK(seen_memory_used_bytes() == used_before);
}

// An allocation owner in the style of compiler_seen/src/bootstrap/
// allocation_owner.seen: it records every allocation the observer reports and
// releases each recorded address itself. A HashMap header is an owner slot
// whose release also frees the map's table, so the table must not be reported
// separately: otherwise releasing the owner frees it twice.
typedef struct {
    uint64_t* addresses;
    int64_t* sizes;
    int64_t* kinds;
    int64_t count;
    int64_t capacity;
    int recording;
} TestOwner;

static int64_t test_owner_find(TestOwner* owner, uint64_t address) {
    for (int64_t i = 0; i < owner->count; i++) {
        if (owner->addresses[i] == address) return i;
    }
    return -1;
}

static void test_owner_erase(TestOwner* owner, int64_t index) {
    owner->count--;
    owner->addresses[index] = owner->addresses[owner->count];
    owner->sizes[index] = owner->sizes[owner->count];
    owner->kinds[index] = owner->kinds[owner->count];
}

static void test_owner_record(TestOwner* owner, uint64_t address, int64_t bytes,
                              int64_t kind) {
    if (test_owner_find(owner, address) >= 0) {
        fprintf(stderr, "FAIL: allocation reported twice\n");
        exit(1);
    }
    if (owner->count == owner->capacity) {
        owner->capacity = owner->capacity ? owner->capacity * 2 : 256;
        owner->addresses = realloc(owner->addresses, (size_t)owner->capacity * 8);
        owner->sizes = realloc(owner->sizes, (size_t)owner->capacity * 8);
        owner->kinds = realloc(owner->kinds, (size_t)owner->capacity * 8);
    }
    owner->addresses[owner->count] = address;
    owner->sizes[owner->count] = bytes;
    owner->kinds[owner->count] = kind;
    owner->count++;
}

static void test_owner_free(uint64_t address, int64_t bytes, int64_t kind) {
    void* pointer = (void*)(uintptr_t)address;
    if (kind < 0) seen_aligned_buffer_free(pointer, bytes, -kind);
    else if (kind == 1) seen_pool_free(pointer, bytes);
    else {
        free(pointer);
        if (kind == 0) seen_memory_release_bytes(bytes);
    }
}

static int64_t test_owner_event(void* context, int64_t event, uint64_t previous,
                                uint64_t current, int64_t bytes, int64_t kind) {
    TestOwner* owner = (TestOwner*)context;
    if (event == 1) {
        if (owner->recording) test_owner_record(owner, current, bytes, kind);
        return 0;
    }
    int64_t prior = test_owner_find(owner, previous);
    if (event == 2) {
        int tracked = prior >= 0;
        if (tracked) test_owner_erase(owner, prior);
        if (tracked || owner->recording) test_owner_record(owner, current, bytes, kind);
    } else if (prior >= 0) {
        int64_t original_bytes = owner->sizes[prior];
        int64_t original_kind = owner->kinds[prior];
        test_owner_erase(owner, prior);
        if (event == 4) {
            test_owner_free(previous, original_bytes, original_kind);
            return 1;
        }
    }
    return 0;
}

static void test_owner_releases_maps_once(void) {
    int64_t used_before = seen_memory_used_bytes();
    for (int round = 0; round < 3; round++) {
        TestOwner owner = { 0 };
        owner.recording = 1;
        CHECK(seen_allocation_observer_install(&owner,
            (uint64_t)(uintptr_t)test_owner_event) == 1);
        // Maps of every kind, grown well past their first table so storage
        // is replaced several times while the observer is attached.
        void* int_map = HashMap_new();
        void* str_map = HashMap_new_str();
        void* str_str = HashMap_new_str_str();
        void* int_str = HashMap_new_int_str();
        void* sized = HashMap_new_with_capacity(10);
        static char names[3000][12];
        for (int i = 0; i < 3000; i++) {
            snprintf(names[i], sizeof(names[i]), "k%d", i);
            HashMap_insert(int_map, i, i * 2);
            HashMap_insert(sized, i * 7, i);
            HashMap_insert_str(str_map, str(names[i]), i);
            HashMap_insert_str_str(str_str, str(names[i]), str("v"));
            HashMap_insert_int_str(int_str, i, str(names[i]));
            if (i % 3 == 0) HashMap_removeOrDefault(int_map, i / 2, -1);
        }
        // One map is freed by the program while the owner is attached:
        // the owner releases it through its own path (event 4).
        if (round == 1) seen_pool_free(sized, 48);
        // Arrays and builders are owned alongside the maps.
        SeenArray* numbers = seen_arr_new_filled_i64(4, 0);
        for (int i = 0; i < 5000; i++) seen_arr_push_i64(numbers, i);
        StringBuilder* sb = (StringBuilder*)StringBuilder_new();
        for (int i = 0; i < 2000; i++) StringBuilder_appendInt(sb, i);
        CHECK(HashMap_size(int_map) > 0 && numbers->len == 5004);

        CHECK(seen_allocation_observer_remove(&owner) == 1);
        // Release everything the owner recorded, headers first in some
        // rounds and last in others, as allocation_owner.seen may.
        if (round == 2) {
            for (int64_t i = owner.count - 1; i >= 0; i--)
                test_owner_free(owner.addresses[i], owner.sizes[i], owner.kinds[i]);
        } else {
            for (int64_t i = 0; i < owner.count; i++)
                test_owner_free(owner.addresses[i], owner.sizes[i], owner.kinds[i]);
        }
        free(owner.addresses);
        free(owner.sizes);
        free(owner.kinds);
        CHECK(seen_memory_used_bytes() == used_before);
    }
}

static void pool_wrong_size(void) {
    void* object = seen_pool_alloc(48);
    seen_pool_free(object, 16);
}

static void pool_interior_pointer(void) {
    char* object = (char*)seen_pool_alloc(48);
    seen_pool_free(object + 8, 48);
}

static void pool_never_allocated(void) {
    char* object = (char*)seen_pool_alloc(48);
    seen_pool_free(object + 48 * 5, 48);
}

int main(int argc, char** argv) {
    seen_runtime_init(argc, argv);
    const char* directory = argc > 1 ? argv[1] : ".";

    // First, while the 48-byte class has handed out a single slot: a pointer
    // past the slab's allocated part is rejected.
    CHECK(child_panics(pool_never_allocated, "not an allocated slot boundary"));

    test_builder_contents();
    test_builder_growth_and_reuse();
    test_builder_view_marker();
    test_builder_legacy_parts();
    test_builder_owner_lifetime();
    test_builder_line_scan();
    test_builder_file(directory);
    CHECK(child_panics(builder_index_out_of_bounds, "index 3 out of bounds for length 3"));
    CHECK(child_panics(builder_store_out_of_bounds, "index -1 out of bounds"));

    test_map_steady_state();
    test_map_presized_never_rehashes();
    test_map_clear();
    test_map_model();
    test_map_string_keys();
    test_owner_releases_maps_once();

    test_pool_returns_memory();
    test_pool_alignment();
    test_pool_churn();
    CHECK(child_panics(pool_wrong_size, "Seen pool release size class mismatch"));
    CHECK(child_panics(pool_interior_pointer, "not an allocated slot boundary"));
    // Last: after this the process is multi-threaded for good.
    test_pool_threads();

    printf("PASS: runtime containers contract (%d checks)\n", checks_run);
    return 0;
}
