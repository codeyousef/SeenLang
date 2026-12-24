// Contract test for value-semantics strings (docs/design/safety-ergonomics.md
// E6, work item I6), built against the whole runtime with
// -fsanitize=address and -fsanitize=undefined by
// tests/misc_root_tests/seen_string_value_contract.sh.
//
// Built with -DSEEN_STRING_TEST_RC=1 this file defines the strong
// seen_string_rc_mode symbol, exactly as a program compiled with automatic
// drop does, and checks the header protocol. Built without it, it checks
// that every other program keeps the old string layout.

#include "seen_runtime.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if SEEN_STRING_TEST_RC
int32_t seen_string_rc_mode = 1;
#endif

void* seen_region_scope_enter(int64_t size, int64_t strategy);
void seen_region_scope_exit(void* region);
void* seen_region_scope_alloc(void* region, int64_t bytes, int64_t alignment);
SeenString seen_float_to_string(double f);
SeenString String_toUpperCase(SeenString s);
SeenString String_reverse(SeenString s);
SeenString String_replace(SeenString s, SeenString old, SeenString replacement);
SeenString trim(SeenString text);
void* String_split(SeenString text, SeenString delimiter);
SeenString seen_arr_get_str_ptr(SeenArray* a, int64_t idx);
void seen_arr_free(SeenArray* arr);
void seen_arr_set_str(SeenArray* arr, int64_t index, SeenString s);
SeenArray* seen_arr_new_str_ptr(void);
void seen_string_release_owned(SeenString value);
SeenString seen_string_clone_owned(SeenString value);

static int checks_run;

#define CHECK(condition)                                                        \
    do {                                                                        \
        checks_run++;                                                           \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

__attribute__((unused)) static SeenString text(const char* value) {
    // A view of a C literal: no header, never counted. Only used as an
    // input to runtime functions, which copy.
    SeenString s = { (int64_t)strlen(value), (char*)value };
    return s;
}

#if SEEN_STRING_TEST_RC

static void test_heap_header_and_fast_path(void) {
    int64_t base = seen_memory_used_bytes();
    SeenString s = seen_str_concat_ss(text("value-"), seen_int_to_string(42));
    // The temporary from seen_int_to_string is released like codegen does.
    CHECK(s.len == 8);
    CHECK(memcmp(s.data, "value-42", 9) == 0);
    CHECK(seen_str_header(s) == 1);
    seen_str_retain(s);
    CHECK(seen_str_header(s) == 2);
    seen_str_release(s);
    CHECK(seen_str_header(s) == 1);
    // Count 1: the only copy, freed without an atomic update.
    seen_str_release(s);
    SeenString digits = seen_int_to_string(7);
    CHECK(seen_str_header(digits) == 1);
    seen_str_release(digits);
    // Leaked "42" from above is the only difference.
    int64_t leaked = seen_memory_used_bytes() - base;
    SeenString probe = seen_int_to_string(42);
    seen_str_release(probe);
    CHECK(seen_memory_used_bytes() - base == leaked);
    CHECK(leaked == 16);
}

static void test_exact_block_size(void) {
    // Every length round-trips through the pool and the malloc path.
    int64_t base = seen_memory_used_bytes();
    for (int64_t len = 1; len < 300; len++) {
        char* buffer = malloc((size_t)len + 1);
        memset(buffer, 'x', (size_t)len);
        buffer[len] = 0;
        SeenString copy = seen_string_clone_owned(text(buffer));
        free(buffer);
        CHECK(copy.len == len);
        CHECK(copy.data[len] == 0);
        CHECK(seen_str_header(copy) == 1);
        seen_str_retain(copy);
        seen_str_release(copy);
        seen_string_release_owned(copy);
    }
    CHECK(seen_memory_used_bytes() == base);
}

static void test_static_and_empty(void) {
    int64_t base = seen_memory_used_bytes();
    SeenString yes = seen_bool_to_string(true);
    SeenString no = seen_bool_to_string(false);
    CHECK(yes.len == 4 && memcmp(yes.data, "true", 4) == 0);
    CHECK(no.len == 5 && memcmp(no.data, "false", 5) == 0);
    CHECK(seen_str_header(yes) == INT64_MIN);
    CHECK(seen_str_header(no) == INT64_MIN);
    for (int i = 0; i < 1000; i++) {
        seen_str_retain(yes);
        seen_str_release(yes);
        seen_str_release(no);
    }
    CHECK(seen_str_header(yes) == INT64_MIN);
    SeenString empty = seen_substring(text("abc"), 2, 1);
    CHECK(empty.len == 0);
    seen_str_retain(empty);
    seen_str_release(empty);
    SeenString zero = { 0, NULL };
    seen_str_retain(zero);
    seen_str_release(zero);
    // An empty result is never a heap block.
    SeenString clone = seen_string_clone_owned(zero);
    CHECK(clone.len == 0 && clone.data != NULL && clone.data[0] == 0);
    seen_string_release_owned(clone);
    CHECK(seen_memory_used_bytes() == base);
}

static void test_returned_inputs_are_copies(void) {
    int64_t base = seen_memory_used_bytes();
    SeenString s = seen_string_clone_owned(text("unchanged"));
    SeenString zero = { 0, NULL };
    SeenString left = seen_str_concat_ss(s, zero);
    SeenString right = seen_str_concat_ss(zero, s);
    SeenString trimmed = trim(s);
    CHECK(left.data == s.data && right.data == s.data &&
        trimmed.data == s.data);
    CHECK(seen_str_header(s) == 4);
    SeenString one = seen_string_clone_owned(text("z"));
    SeenString reversed = String_reverse(one);
    CHECK(reversed.data == one.data && seen_str_header(one) == 2);
    seen_str_release(reversed);
    seen_str_release(one);
    seen_str_release(trimmed);
    seen_str_release(right);
    seen_str_release(left);
    seen_str_release(s);
    CHECK(seen_memory_used_bytes() == base);
}

static void test_producers_return_owned_heap_strings(void) {
    int64_t base = seen_memory_used_bytes();
    SeenString source = seen_string_clone_owned(text("  Hello, World  "));
    SeenString results[6];
    results[0] = trim(source);
    results[1] = String_toUpperCase(source);
    results[2] = String_reverse(source);
    results[3] = String_replace(source, text("l"), text("L"));
    results[4] = seen_substring(source, 2, 7);
    results[5] = seen_float_to_string(2.5);
    for (int i = 0; i < 6; i++) {
        CHECK(seen_str_header(results[i]) == 1);
        CHECK(results[i].data[results[i].len] == 0);
    }
    CHECK(memcmp(results[0].data, "Hello, World", 12) == 0);
    CHECK(memcmp(results[3].data, "  HeLLo, WorLd  ", 16) == 0);
    SeenArray* parts = (SeenArray*)String_split(results[0], text(", "));
    CHECK(parts->len == 2);
    for (int64_t i = 0; i < parts->len; i++) {
        SeenString part = seen_arr_get_str_ptr(parts, i);
        CHECK(seen_str_header(part) == 1);
        seen_str_release(part);
    }
    seen_arr_free(parts);
    for (int i = 0; i < 6; i++) seen_str_release(results[i]);
    seen_str_release(source);
    CHECK(seen_memory_used_bytes() == base);
}

static void test_region_strings_are_never_counted(void) {
    void* region = seen_region_scope_enter(0, 0);
    // Explicit regional C capability: retain/release remain physical no-ops.
    char* block = seen_region_scope_alloc(region, 24, 8);
    *(int64_t*)block = INT64_MIN + 1;
    memcpy(block + 8, "region-owned", 13);
    SeenString inside = {12, block + 8};
    CHECK(seen_str_header(inside) == INT64_MIN + 1);
    seen_str_retain(inside);
    seen_str_release(inside);
    seen_str_release(inside);
    CHECK(seen_str_header(inside) == INT64_MIN + 1);
    seen_region_scope_exit(region);
}

static void test_owned_copy_strings_outlive_region(void) {
    int64_t base = seen_memory_used_bytes();
    void* region = seen_region_scope_enter(0, 0);
    SeenString owned = seen_string_clone_owned(text("heap-owned-copy"));
    CHECK(seen_str_header(owned) == 1);
    seen_str_retain(owned);
    CHECK(seen_str_header(owned) == 2);
    char* block = seen_region_scope_alloc(region, 24, 8);
    *(int64_t*)block = INT64_MIN + 1;
    memcpy(block + 8, "regional", 9);
    SeenString regional = {8, block + 8};
    SeenString promoted = seen_str_take(regional);
    SeenString transferred = seen_str_transfer_owned(regional);
    CHECK(promoted.data != regional.data && transferred.data != regional.data);
    CHECK(seen_str_header(promoted) == 1 && seen_str_header(transferred) == 1);
    seen_region_scope_exit(region);
    CHECK(owned.len == 15 && memcmp(owned.data, "heap-owned-copy", 15) == 0);
    CHECK(memcmp(promoted.data, "regional", 8) == 0);
    CHECK(memcmp(transferred.data, "regional", 8) == 0);
    CHECK(seen_str_header(owned) == 2);
    seen_str_release(owned); seen_str_release(owned);
    seen_str_release(promoted); seen_str_release(transferred);
    CHECK(seen_memory_used_bytes() == base);
}

#define THREADS 8
#define ROUNDS 200000

static SeenString g_shared;

static void* copy_and_drop(void* unused) {
    (void)unused;
    for (int i = 0; i < ROUNDS; i++) {
        seen_str_retain(g_shared);
        seen_str_release(g_shared);
    }
    return NULL;
}

static void test_cross_thread_copies(void) {
    int64_t base = seen_memory_used_bytes();
    g_shared = seen_string_clone_owned(text("shared across threads"));
    pthread_t threads[THREADS];
    for (int i = 0; i < THREADS; i++) {
        CHECK(pthread_create(&threads[i], NULL, copy_and_drop, NULL) == 0);
    }
    for (int i = 0; i < THREADS; i++) pthread_join(threads[i], NULL);
    CHECK(seen_str_header(g_shared) == 1);
    seen_str_release(g_shared);
    CHECK(seen_memory_used_bytes() == base);
}

// Array assignment must take an owned copy, not keep a C-call thunk's view
// into its temporary frame.
static void test_array_set_owns_views(void) {
    int64_t base = seen_memory_used_bytes();
    int64_t slot[3];
    char* bytes = (char*)&slot[1];
    seen_str_mark_view_buffer(bytes);
    memcpy(bytes, "inline", 6);
    SeenString view = { 6, bytes };

    SeenArray* array = seen_arr_new_str_ptr();
    CHECK(array != NULL);
    seen_arr_push_str(array, text(""));
    seen_arr_set_str(array, 0, view);

    // The C-call thunk's view storage is dead as soon as the call returns.
    memset(bytes, 'x', 6);
    SeenString stored = seen_arr_get_str_ptr(array, 0);
    CHECK(seen_str_len(stored) == 6);
    CHECK(memcmp(seen_str_ptr(&stored), "inline", 6) == 0);
    seen_str_release(stored);
    seen_arr_free(array);
    CHECK(seen_memory_used_bytes() == base);
}

// A view (StringBuilder.view()) is non-owning: copying and dropping it is
// free, keeping it makes an owned copy that outlives the buffer.
static void test_views(void) {
    int64_t base = seen_memory_used_bytes();
    char* block = malloc(8 + 32);
    char* bytes = block + 8;
    seen_str_mark_view_buffer(bytes);
    memcpy(bytes, "builder bytes", 14);
    SeenString view = { 13, bytes };
    CHECK(seen_str_header(view) == INT64_MIN + 2);
    for (int i = 0; i < 100; i++) {
        seen_str_retain(view);
        seen_str_release(view);
    }
    CHECK(seen_str_header(view) == INT64_MIN + 2);
    SeenString kept = seen_str_take(view);
    CHECK(kept.data != view.data && seen_str_header(kept) == 1);
    memset(bytes, 'x', 13);
    free(block);
    CHECK(memcmp(kept.data, "builder bytes", 13) == 0);
    SeenString again = seen_str_take(kept);
    CHECK(again.data == kept.data && seen_str_header(kept) == 2);
    seen_str_release(again);
    seen_str_release(kept);
    CHECK(seen_memory_used_bytes() == base);
}

// Runtime producers (__ExecuteCommand, seen_json_end_object,
// seen_json_object_get) must return strings carrying a valid RC header so
// retain/release never reads or mutates allocator metadata before data.
extern CommandResult* __ExecuteCommand(SeenString cmd);
extern int64_t seen_json_start_object(int64_t unused);
extern void seen_json_key_str(int64_t jb_handle, SeenString key, SeenString val);
extern SeenString seen_json_end_object(int64_t jb_handle);
extern SeenString seen_json_object_get(SeenString json, SeenString key);

static void test_command_and_json_strings(void) {
    CommandResult* cmd = __ExecuteCommand(text("printf hello-rc"));
    CHECK(cmd != NULL && cmd->success);
    CHECK(cmd->output.len == 8 && memcmp(cmd->output.data, "hello-rc", 8) == 0);
    CHECK(seen_str_header(cmd->output) == 1);
    seen_str_retain(cmd->output);
    CHECK(seen_str_header(cmd->output) == 2);
    seen_str_release(cmd->output);
    seen_str_release(cmd->output);
    free(cmd);

    int64_t base = seen_memory_used_bytes();
    int64_t jb = seen_json_start_object(0);
    seen_json_key_str(jb, text("k"), text("value"));
    SeenString encoded = seen_json_end_object(jb);
    CHECK(encoded.len > 0 && seen_str_header(encoded) == 1);
    SeenString extracted = seen_json_object_get(encoded, text("k"));
    CHECK(extracted.len == 7 && memcmp(extracted.data, "\"value\"", 7) == 0);
    CHECK(seen_str_header(extracted) == 1);
    seen_str_retain(extracted);
    CHECK(seen_str_header(extracted) == 2);
    seen_str_release(extracted);
    seen_str_release(extracted);
    seen_str_release(encoded);
    CHECK(seen_memory_used_bytes() == base);
}

int main(void) {
    CHECK(seen_str_rc_mode_active() == 1);
    test_views();
    test_array_set_owns_views();
    test_command_and_json_strings();
    test_heap_header_and_fast_path();
    test_exact_block_size();
    test_static_and_empty();
    test_returned_inputs_are_copies();
    test_producers_return_owned_heap_strings();
    test_region_strings_are_never_counted();
    test_owned_copy_strings_outlive_region();
    test_cross_thread_copies();
    printf("PASS: string value runtime contract, rc mode (%d checks)\n",
        checks_run);
    return 0;
}

#else

int main(void) {
    // Without the strong symbol nothing changes: no header, no counting,
    // inputs returned unchanged are not copied.
    CHECK(seen_str_rc_mode_active() == 0);
    int64_t base = seen_memory_used_bytes();
    SeenString s = seen_int_to_string(1234567);
    // Seven digits and a NUL fit one 8-byte pool slot: no header word.
    CHECK(seen_memory_used_bytes() - base == 8);
    SeenString zero = { 0, NULL };
    SeenString same = seen_str_concat_ss(s, zero);
    CHECK(same.data == s.data);
    SeenString yes = seen_bool_to_string(true);
    CHECK(yes.len == 4 && memcmp(yes.data, "true", 4) == 0);
    printf("PASS: string value runtime contract, legacy layout (%d checks)\n",
        checks_run);
    return 0;
}

#endif
