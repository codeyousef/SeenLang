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
/* Model ramp, suspension, different resumer, nested task and cancellation.
 * No task may borrow the caller's allocator stack or leave its own installed. */
static int async_captured_drops;
static void async_captured_drop(int64_t word) {
    assert(seen_region_owns((void*)(intptr_t)word));
    ++async_captured_drops;
}
static void async_region_context(void) {
    int64_t baseline = seen_memory_used_bytes();
    void* caller = seen_region_scope_enter(4096, 0);
    void* frame = seen_inline_storage_alloc_owned(192, 64);
    assert(!seen_region_owns(frame) && (uintptr_t)frame % 64 == 0);
    void* captured = seen_inline_storage_alloc(32, 8);
    void* context[4];
    seen_async_context_enter(context);
    assert(seen_region_scope_depth() == 0);
    assert(seen_region_owns(captured));
    assert(seen_region_defer_drop(captured, async_captured_drop));
    seen_inline_storage_free(captured, 32, 8);
    void* task = seen_region_scope_enter(4096, 0);
    unsigned char* task_bytes = seen_inline_storage_alloc(24, 8);
    memset(task_bytes, 91, 24);
    assert(seen_region_owns(task_bytes));
    seen_async_context_suspend(context);
    assert(seen_region_scope_depth() == 1 && seen_route_live_tls == caller);
    void* other = seen_region_scope_enter(4096, 0);
    seen_async_context_resume(context);
    assert(seen_region_scope_depth() == 1 && seen_route_live_tls == task);
    assert(task_bytes[23] == 91 && seen_region_owns(task_bytes));
    void* child[4];
    seen_async_context_enter(child);
    assert(seen_region_scope_depth() == 0);
    assert(seen_region_owns(captured) && seen_region_owns(task_bytes));
    assert(seen_region_defer_drop(captured, async_captured_drop));
    void* child_region = seen_region_scope_enter(4096, 0);
    seen_async_context_suspend(child);
    assert(seen_route_live_tls == task);
    seen_async_context_resume(child);
    assert(seen_route_live_tls == child_region);
    seen_region_scope_exit(child_region);
    seen_async_context_suspend(child);
    assert(seen_route_live_tls == task);
    /* Task cancellation closes task regions before restoring its resumer. */
    seen_region_scope_exit(task);
    seen_async_context_suspend(context);
    assert(seen_region_scope_depth() == 2 && seen_route_live_tls == other);
    seen_region_scope_exit(other);
    assert(async_captured_drops == 0);
    seen_region_scope_exit(caller);
    assert(async_captured_drops == 1);
    /* Frame remains valid after the original call's complete region exit. */
    memset(frame, 79, 192);
    assert(((unsigned char*)frame)[191] == 79);
    seen_inline_storage_free(frame, 192, 64);
    assert(seen_memory_used_bytes() == baseline);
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
static void owned_copy_region_escape(void) {
    int64_t baseline = seen_memory_used_bytes();
    int before = destroyed;
    void* region = seen_region_scope_enter(1024, 0);
    TextValue* value = seen_value_alloc_owned(sizeof(*value), 64);
    assert(!seen_region_owns(value) && ((uintptr_t)value % 64) == 0);
    value->text = seen_int_to_string(192837465);
    assert(seen_str_header(value->text) == 1);
    seen_value_region_cleanup(value, text_fields);
    seen_value_retain(value);
    seen_region_scope_exit(region);
    assert(destroyed == before && value->text.len == 9);
    assert(memcmp(value->text.data, "192837465", 9) == 0);
    assert(!seen_value_release(value));
    assert(seen_value_release(value));
    text_fields((int64_t)(intptr_t)value);
    seen_value_free(value, sizeof(*value), 64);
    assert(destroyed == before + 1);
    assert(seen_memory_used_bytes() == baseline);
}
/* Mirrors generated ordinary __drop / __region_drop dispatch. Regional edges
 * must schedule rather than recurse, while an owned outer heap resource drops
 * normally. The repeated/cyclic edges exercise dedup after callbacks complete. */
typedef struct RegionalNode {
    struct RegionalNode* next;
    struct RegionalNode* other;
    TextValue* outside;
    SeenString text;
} RegionalNode;
static int regional_nodes_dropped, regional_heap_dropped;
static void regional_node_drop(int64_t handle);
static void regional_node_body(int64_t handle) {
    RegionalNode* node = (RegionalNode*)(intptr_t)handle;
    regional_nodes_dropped++;
    regional_node_drop((int64_t)(intptr_t)node->next);
    regional_node_drop((int64_t)(intptr_t)node->other);
    if (node->outside) {
        seen_str_release(node->outside->text);
        seen_inline_storage_free(node->outside, sizeof(TextValue), 8);
        regional_heap_dropped++;
    }
    seen_str_release(node->text);
    seen_inline_storage_free(node, sizeof(*node), 8);
}
static void regional_node_drop(int64_t handle) {
    if (!handle) return;
    void* node = (void*)(intptr_t)handle;
    if (!seen_region_defer_drop(node, regional_node_body))
        regional_node_body(handle);
}
static void regional_graph_cleanup(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenString outside = seen_int_to_string(987654321);
    TextValue* owned = seen_inline_storage_alloc(sizeof(*owned), 8);
    owned->text = seen_int_to_string(123456789);
    void* outer = seen_region_scope_enter(4096, 0);
    RegionalNode* first = NULL;
    RegionalNode* previous = NULL;
    for (int i = 0; i < 5000; ++i) {
        RegionalNode* node = seen_inline_storage_alloc(sizeof(*node), 8);
        node->next = NULL;
        node->other = first;
        node->outside = i == 0 ? owned : NULL;
        node->text = outside;
        seen_str_retain(outside);
        if (previous) previous->next = node;
        else first = node;
        previous = node;
    }
    previous->next = first;
    first->other = first;
    assert(seen_str_header(outside) == 5001);
    void* inner = seen_region_scope_enter(256, 0);
    regional_node_drop((int64_t)(intptr_t)first);
    regional_node_drop((int64_t)(intptr_t)previous);
    seen_region_scope_exit(inner);
    assert(regional_nodes_dropped == 0 && regional_heap_dropped == 0);
    regional_node_drop((int64_t)(intptr_t)first);
    seen_region_scope_exit(outer);
    assert(regional_nodes_dropped == 5000 && regional_heap_dropped == 1);
    assert(seen_str_header(outside) == 1);
    seen_str_release(outside);
    assert(seen_memory_used_bytes() == baseline);
}

static void linked_string_counts(void) {
    int64_t baseline = seen_memory_used_bytes();
    SeenString outside = seen_int_to_string(246813579);
    SeenLinkedListStr* list = LinkedList_new_str();
    LinkedList_pushBack_str(list, outside);
    LinkedList_pushFront_str(list, outside);
    assert(seen_str_header(outside) == 3);
    /* Peek is a borrowed projection; only its materialization header is owned. */
    int64_t peek = LinkedList_peekFront_str(list);
    assert(seen_str_header(outside) == 3);
    assert(((SeenString*)((char*)(intptr_t)peek + 8))->data == outside.data);
    seen_pool_free((void*)(intptr_t)peek, 24);
    /* Pop transfers a list count into the owning Option without another retain. */
    int64_t popped = LinkedList_popBack_str(list);
    assert(seen_str_header(outside) == 3 && list->length == 1);
    seen_str_release(*(SeenString*)((char*)(intptr_t)popped + 8));
    seen_pool_free((void*)(intptr_t)popped, 24);
    assert(seen_str_header(outside) == 2);
    LinkedList_clear_str(list);
    LinkedList_clear_str(list);
    assert(seen_str_header(outside) == 1);
    LinkedList_free_str(list);
    void* region = seen_region_scope_enter(1024, 0);
    list = LinkedList_new_str();
    LinkedList_pushBack_str(list, outside);
    assert(seen_str_header(outside) == 2);
    LinkedList_free_str(list);
    assert(seen_str_header(outside) == 1);
    seen_region_scope_exit(region);
    /* A view must be copied, never retained as stack storage. */
    struct { int64_t header; char bytes[5]; } view = {SEEN_STRING_VIEW_HEADER, "view"};
    SeenString borrowed = {4, view.bytes};
    list = LinkedList_new_str();
    LinkedList_pushBack_str(list, borrowed);
    view.bytes[0] = 'x';
    assert(list->head->value.data[0] == 'v');
    assert(seen_str_header(list->head->value) == 1);
    LinkedList_free_str(list);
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

/* A direct owning field projection may outlive the moving function's stack.
 * Model generated typed callbacks: validity is keyed by address AND callback,
 * so offset-zero parent/child places do not consume one another's state. */
typedef struct InlineMark { int64_t number; } InlineMark;
typedef struct InlinePair { InlineMark first, second; } InlinePair;
static int inline_marks_dropped;
static int64_t inline_marks_weight;
static void inline_mark_drop(int64_t word) {
    InlineMark* mark = (InlineMark*)(intptr_t)word;
    if (!seen_region_inline_live(mark, inline_mark_drop)) return;
    ++inline_marks_dropped;
    inline_marks_weight += mark->number;
}
static void inline_pair_fields(int64_t word) {
    InlinePair* pair = (InlinePair*)(intptr_t)word;
    if (!seen_region_inline_live(pair, inline_pair_fields)) return;
    inline_mark_drop((int64_t)(intptr_t)&pair->first);
    inline_mark_drop((int64_t)(intptr_t)&pair->second);
}
static void move_regional_inline_field(InlinePair* pair) {
    InlineMark moved = pair->first;
    seen_region_inline_set_live(&pair->first, inline_mark_drop, 0);
    memset(&pair->first, 0, sizeof(pair->first));
    inline_mark_drop((int64_t)(intptr_t)&moved);
    assert(seen_region_defer_drop(pair, inline_pair_fields));
}
static void regional_inline_places(void) {
    int64_t baseline = seen_memory_used_bytes();
    int before = inline_marks_dropped;
    int64_t weight = inline_marks_weight;
    void* region = seen_region_scope_enter(4096, 0);
    InlinePair* pair = seen_region_scope_alloc(region, sizeof(*pair), 8);
    pair->first.number = 0;  // a genuine initialized zero value must drop
    pair->second.number = 11;
    move_regional_inline_field(pair);
    assert(inline_marks_dropped == before + 1);
    assert(!seen_region_inline_live(&pair->first, inline_mark_drop));
    assert(seen_region_inline_live(pair, inline_pair_fields));
    assert(seen_region_inline_live(&pair->second, inline_mark_drop));
    void* task[4];
    seen_async_context_enter(task);
    // Ownership lookup remains authoritative while task allocations are isolated.
    assert(!seen_region_inline_live(&pair->first, inline_mark_drop));
    seen_region_inline_set_live(&pair->second, inline_mark_drop, 0);
    seen_async_context_suspend(task);
    assert(!seen_region_inline_live(&pair->second, inline_mark_drop));
    pair->second.number = 23;
    seen_region_inline_set_live(&pair->second, inline_mark_drop, 1);
    // Grow the index without invalidating records or creating per-place heap
    // allocations. Parent and first-field keys deliberately share addresses.
    InlineMark* many = seen_region_scope_alloc(region, 1000 * sizeof(*many), 8);
    for (int i = 0; i < 1000; ++i) {
        many[i].number = i;
        seen_region_inline_set_live(&many[i], inline_mark_drop, 0);
    }
    for (int i = 0; i < 1000; ++i) {
        assert(!seen_region_inline_live(&many[i], inline_mark_drop));
        assert(seen_region_inline_live(&many[i], inline_pair_fields));
    }
    assert(!seen_region_inline_live(&pair->first, inline_mark_drop));
    seen_region_scope_exit(region);  // moving helper's stack has long returned
    assert(inline_marks_dropped == before + 2);
    assert(inline_marks_weight == weight + 23);
    assert(seen_memory_used_bytes() == baseline);
    InlineMark heap = {0};
    seen_region_inline_set_live(&heap, inline_mark_drop, 0);
    assert(seen_region_inline_live(&heap, inline_mark_drop));
    inline_mark_drop((int64_t)(intptr_t)&heap);
    assert(inline_marks_dropped == before + 3);
}

static void release_regional_inline_drain(SeenArray* array) {
    // Snapshot one consumed element; this frame is gone before region teardown.
    int64_t consumed = 1;
    seen_arr_drop_drained_typed(array, consumed, sizeof(InlineMark), 8,
        inline_mark_drop);
    consumed = 0;
    (void)consumed;
}
static void drained_inline_places(void) {
    int64_t baseline = seen_memory_used_bytes();
    for (int consumed = 0; consumed <= 3; ++consumed) {
        int before = inline_marks_dropped;
        SeenArray* array = seen_arr_new_typed_zero(sizeof(InlineMark), 8, 3);
        for (int i = 0; i < consumed; ++i) {
            InlineMark value = ((InlineMark*)array->data)[i];
            seen_arr_forget_at(array, i);
            inline_mark_drop((int64_t)(intptr_t)&value);
        }
        seen_arr_drop_drained_typed(array, consumed, sizeof(InlineMark), 8,
            inline_mark_drop);
        // Initialized zeros drop; consumed zeros do not drop a second time.
        assert(inline_marks_dropped == before + 3);
        assert(seen_memory_used_bytes() == baseline);
    }
    int before = inline_marks_dropped;
    void* region = seen_region_scope_enter(4096, 0);
    SeenArray* array = seen_arr_new_typed_zero(sizeof(InlineMark), 8, 3);
    seen_arr_forget_at(array, 0);
    release_regional_inline_drain(array);
    assert(inline_marks_dropped == before);
    seen_region_scope_exit(region);
    assert(inline_marks_dropped == before + 2);
    assert(seen_memory_used_bytes() == baseline);
}

typedef struct ImmediateNode {
    struct ImmediateNode* child;
    int64_t number;
} ImmediateNode;
static int immediate_nodes_dropped;
static int64_t immediate_nodes_weight;
static void immediate_node_drop(int64_t word);
static void immediate_node_body(int64_t word) {
    ImmediateNode* node = (ImmediateNode*)(intptr_t)word;
    if (!seen_region_inline_begin_cleanup(node, immediate_node_drop)) return;
    ++immediate_nodes_dropped;
    immediate_nodes_weight += node->number;
    if (node->child) immediate_node_drop((int64_t)(intptr_t)node->child);
    seen_pool_free(node, sizeof(*node));
}
static void immediate_node_drop(int64_t word) {
    if (!word) return;
    if (seen_region_defer_drop((void*)(intptr_t)word, immediate_node_body)) return;
    immediate_node_body(word);
}
static int immediate_parent_drops, immediate_zero_child_drops;
static void immediate_zero_child(int64_t word) {
    if (seen_region_inline_begin_cleanup((void*)(intptr_t)word, immediate_zero_child))
        ++immediate_zero_child_drops;
}
static void immediate_parent_drop(int64_t word);
static void immediate_parent_body(int64_t word) {
    if (!seen_region_inline_begin_cleanup((void*)(intptr_t)word, immediate_parent_drop)) return;
    ++immediate_parent_drops;
    /* Parent and its initialized-zero first field share an address, not a key. */
    immediate_zero_child(word);
}
static void immediate_parent_drop(int64_t word) {
    if (!seen_region_defer_drop((void*)(intptr_t)word, immediate_parent_body))
        immediate_parent_body(word);
}
static void immediate_regional_cleanup(void) {
    int64_t baseline = seen_memory_used_bytes();
    void* region = seen_region_scope_enter(4096, 0);
    ImmediateNode* nodes = seen_region_scope_alloc(region, 4 * sizeof(*nodes), 8);
    for (int i = 0; i < 4; ++i) {
        nodes[i].child = i < 2 ? &nodes[i + 1] : NULL;
        nodes[i].number = i + 1;
        immediate_node_drop((int64_t)(intptr_t)&nodes[i]);
    }
    assert(immediate_nodes_dropped == 0);
    assert(((SeenRouteRegion*)region)->inline_place_count == 0);
    seen_region_drop_now((int64_t)(intptr_t)&nodes[0], immediate_node_drop);
    assert(immediate_nodes_dropped == 3 && immediate_nodes_weight == 6);
    seen_region_drop_now((int64_t)(intptr_t)&nodes[0], immediate_node_drop);
    assert(immediate_nodes_dropped == 3);
    /* Restoration: an unrelated ordinary drop still waits for region exit. */
    immediate_node_drop((int64_t)(intptr_t)&nodes[3]);
    assert(immediate_nodes_dropped == 3);
    int64_t* zero = seen_region_scope_alloc(region, 8, 8);
    *zero = 0;
    immediate_parent_drop((int64_t)(intptr_t)zero);
    seen_region_drop_now((int64_t)(intptr_t)zero, immediate_parent_drop);
    assert(immediate_parent_drops == 1 && immediate_zero_child_drops == 1);
    assert(!seen_region_inline_live(zero, immediate_parent_drop));
    assert(!seen_region_inline_live(zero, immediate_zero_child));
    size_t marked = ((SeenRouteRegion*)region)->inline_place_count;
    assert(seen_region_inline_begin_cleanup(&nodes[3], immediate_node_drop));
    assert(((SeenRouteRegion*)region)->inline_place_count == marked);
    seen_region_drop_now(0, immediate_node_drop);
    seen_region_drop_now((int64_t)(intptr_t)zero, NULL);
    seen_region_scope_exit(region);
    assert(immediate_nodes_dropped == 4 && immediate_nodes_weight == 10);
    assert(immediate_parent_drops == 1 && immediate_zero_child_drops == 1);
    assert(seen_memory_used_bytes() == baseline);
    ImmediateNode* heap = seen_pool_alloc(sizeof(*heap));
    *heap = (ImmediateNode){NULL, 5};
    seen_region_drop_now((int64_t)(intptr_t)heap, immediate_node_drop);
    assert(immediate_nodes_dropped == 5 && immediate_nodes_weight == 15);
    assert(seen_memory_used_bytes() == baseline);
    region = seen_region_scope_enter(4096, 0);
    int64_t* ordinary_zero = seen_region_scope_alloc(region, 8, 8);
    *ordinary_zero = 0;
    immediate_parent_body((int64_t)(intptr_t)ordinary_zero);
    assert(((SeenRouteRegion*)region)->inline_place_count == 0);
    seen_region_scope_exit(region);
    assert(seen_memory_used_bytes() == baseline);
}

int main(void) {
    seen_string_rc_enable();
    inline_storage_alignment();
    regional_inline_places();
    drained_inline_places();
    immediate_regional_cleanup();
    async_region_context();
    check_value_globals();
    region_field_counts();
    owned_copy_region_escape();
    regional_graph_cleanup();
    linked_string_counts();
    one(8, 8); one(24, 8); one(24, 16); one(32, 16); one(64, 32); one(128, 64);
    assert(!seen_value_release(NULL));
    seen_value_retain(NULL);
    puts("PASS: immutable value reference counts preserve alignment and allocation budget");
    return 0;
}
