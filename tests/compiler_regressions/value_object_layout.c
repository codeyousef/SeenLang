#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

static void inline_storage_alignment(void) {
    const int64_t alignments[] = {8, 16, 32, 64, 128, 256};
    int64_t baseline = seen_memory_used_bytes();
    for (unsigned i = 0; i < sizeof(alignments) / sizeof(alignments[0]); ++i) {
        int64_t alignment = alignments[i];
        int64_t bytes = alignment * 3;
        unsigned char* storage = seen_inline_storage_alloc(bytes, alignment);
        assert((uintptr_t)storage % (uintptr_t)alignment == 0);
        memset(storage, 67, (size_t)bytes);
        assert(storage[bytes - 1] == 67);
        seen_inline_storage_free(storage, bytes, alignment);
        assert(seen_memory_used_bytes() == baseline);
        void* region = seen_region_scope_enter(4096, 0);
        storage = seen_inline_storage_alloc(bytes, alignment);
        assert((uintptr_t)storage % (uintptr_t)alignment == 0);
        memset(storage, 83, (size_t)bytes);
        seen_inline_storage_free(storage, bytes, alignment);
        seen_region_scope_exit(region);
        assert(seen_memory_used_bytes() == baseline);
    }
}
static void one(int64_t bytes, int64_t alignment) {
    int64_t baseline = seen_memory_used_bytes();
    unsigned char* payload = seen_value_alloc(bytes, alignment);
    assert((uintptr_t)payload % (uintptr_t)alignment == 0);
    assert(((int64_t*)payload)[-1] == 1);
    memset(payload, 71, (size_t)bytes);
    seen_value_retain(payload);
    assert(((int64_t*)payload)[-1] == 2);
    assert(!seen_value_release(payload));
    assert(payload[bytes - 1] == 71);
    assert(seen_value_release(payload));
    seen_value_free(payload, bytes, alignment);
    assert(seen_memory_used_bytes() == baseline);
}
typedef struct { SeenString text; } TextValue;
static int destroyed;
static void text_fields(int64_t handle) {
    TextValue* value = (TextValue*)(intptr_t)handle;
    seen_str_release(value->text);
    destroyed++;
}
static void region_field_counts(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenString outside = seen_int_to_string(1234567);
    assert(seen_str_header(outside) == 1);
    void* region = seen_region_scope_enter(1024, 0);
    TextValue* value = seen_value_alloc(sizeof(TextValue), 8);
    value->text = outside;
    seen_str_retain(outside);
    seen_value_region_cleanup(value, text_fields);
    assert(seen_str_header(outside) == 2);
    seen_value_retain(value);
    assert(!seen_value_release(value));
    assert(!seen_value_release(value));
    assert(destroyed == 0 && seen_str_header(outside) == 2);
    seen_region_scope_exit(region);
    assert(destroyed == 1 && seen_str_header(outside) == 1);
    seen_str_release(outside);
    assert(seen_memory_used_bytes() == baseline);
}
static TextValue* process_value;
static _Thread_local TextValue* thread_value;
static int process_slots_dropped, thread_slots_dropped, replaced_values_dropped;
static int alias_callbacks_run;
static int64_t globals_baseline;

static TextValue* global_text_value(int64_t number) {
    TextValue* value = seen_value_alloc(sizeof(*value), 8);
    value->text = seen_int_to_string(number);
    return value;
}
static void release_global_text(TextValue* value) {
    if (seen_value_release(value)) {
        seen_str_release(value->text);
        seen_value_free(value, sizeof(*value), 8);
    }
}
static void drop_process_slot(int64_t address) {
    TextValue** slot = (TextValue**)(intptr_t)address;
    assert(slot == &process_value && *slot);
    TextValue* owned = *slot;
    *slot = NULL;
    release_global_text(owned);
    ++process_slots_dropped;
}
static void drop_thread_slot(int64_t address) {
    TextValue** slot = (TextValue**)(intptr_t)address;
    assert(slot == &thread_value && *slot);
    TextValue* owned = *slot;
    *slot = NULL;
    release_global_text(owned);
    __atomic_fetch_add(&thread_slots_dropped, 1, __ATOMIC_RELAXED);
}
static void equivalent_import_callback(int64_t address) {
    ++alias_callbacks_run;
    drop_thread_slot(address);
}
static int64_t global_worker(int64_t number) {
    assert(!thread_value);
    thread_value = global_text_value(number);
    seen_value_track_global(&thread_value, drop_thread_slot, 1);
    seen_value_track_global(&thread_value, equivalent_import_callback, 1);
    TextValue* old = thread_value;
    thread_value = global_text_value(number + 1);
    release_global_text(old);
    __atomic_fetch_add(&replaced_values_dropped, 1, __ATOMIC_RELAXED);
    seen_value_track_global(&thread_value, drop_thread_slot, 1);
    assert(seen_str_header(thread_value->text) == 1);
    return 0;
}
static void check_value_globals_at_exit(void) {
    assert(!process_value && !thread_value);
    assert(process_slots_dropped == 1);
    assert(thread_slots_dropped == 3 && replaced_values_dropped == 2);
    assert(alias_callbacks_run == 0);
    assert(seen_memory_used_bytes() == globals_baseline);
    puts("PASS: Value globals finalize current slots once on worker and process exit");
}
static void check_value_globals(void) {
    globals_baseline = seen_memory_used_bytes();
    assert(atexit(check_value_globals_at_exit) == 0);
    process_value = global_text_value(100001);
    seen_value_track_global(&process_value, drop_process_slot, 0);
    seen_value_track_global(&process_value, drop_process_slot, 0);
    thread_value = global_text_value(200001);
    seen_value_track_global(&thread_value, drop_thread_slot, 1);
    int64_t before_workers = seen_memory_used_bytes();
    int64_t first = __RawThreadCreate((int64_t)(intptr_t)global_worker, 300001);
    int64_t second = __RawThreadCreate((int64_t)(intptr_t)global_worker, 400001);
    assert(first && second);
    __RawThreadJoin(first);
    __RawThreadJoin(second);
    assert(thread_slots_dropped == 2 && replaced_values_dropped == 2);
    assert(seen_memory_used_bytes() == before_workers);
    assert(process_slots_dropped == 0 && process_value && thread_value);
}

int main(void) {
    seen_string_rc_enable();
    inline_storage_alignment();
    check_value_globals();
    region_field_counts();
    one(8, 8); one(24, 8); one(24, 16); one(32, 16); one(64, 32); one(128, 64);
    assert(!seen_value_release(NULL));
    seen_value_retain(NULL);
    puts("PASS: immutable value reference counts preserve alignment and allocation budget");
    return 0;
}
