/* Exercise real scoped continuation storage without depending on codegen. */
#include "../../seen_runtime/seen_runtime.c"
#include <assert.h>

typedef struct DropNode {
    struct DropNode* next;
    int64_t parent_link;
    int64_t index;
    int64_t suffix_live;
    int64_t link_allocated;
} DropNode;
static int64_t entered, left, expected_count;
static int64_t links_observed;
static void ordered_step(int64_t owner, void* worklist, void* opaque) {
    DropNode* node = (DropNode*)(uintptr_t)owner;
    int64_t* state = opaque;
    assert(seen_region_owns(state) == 0);
    if (state[0] == 0) {
        assert(node->index == entered++);
        assert(node->suffix_live == 1);
        if (node->parent_link) {
            DropNode* parent = seen_link_check(node->parent_link);
            /* A child destructor can observe the live parent's later field.
             * It must never observe a reversed chain or already freed parent. */
            assert(parent->suffix_live == 1 && parent->next == NULL);
            ++links_observed;
        }
        DropNode* next = node->next;
        node->next = NULL;
        state[0] = 1;
        state[1] = node->index ^ 0x5a5a;
        if (next) {
            /* No access to state after this call: growth may relocate it. */
            seen_drop_frames_push(worklist, (int64_t)(uintptr_t)next,
                ordered_step, 24);
        }
        return;
    }
    assert(state[0] == 1 && state[1] == (node->index ^ 0x5a5a));
    assert(node->index == expected_count - 1 - left++);
    assert(node->suffix_live == 1);
    node->suffix_live = 0;
    if (node->link_allocated) seen_link_free(node);
    else seen_checked_free(node, sizeof(*node));
    seen_drop_frames_finish(worklist);
}
static DropNode* make_nodes(int64_t count, bool links) {
    DropNode* root = NULL;
    int64_t child_link = 0;
    for (int64_t i = count; i-- > 0;) {
        DropNode* node = links ? seen_link_alloc(sizeof(*node))
            : seen_try_malloc(sizeof(*node));
        assert(node);
        *node = (DropNode){root, 0, i, 1, links};
        if (links && root) {
            child_link = seen_link_make(node);
            root->parent_link = child_link;
        }
        root = node;
    }
    return root;
}
static void run_ordered(int64_t count, bool links, bool region) {
    int64_t baseline = seen_memory_used_bytes();
    int64_t live_before = seen_link_live_count();
    DropNode* root = make_nodes(count, links);
    void* scope = region ? seen_region_scope_enter(128, 0) : NULL;
    int64_t regional_before = region ? seen_region_scope_used(scope) : 0;
    entered = left = links_observed = 0;
    expected_count = count;
    seen_drop_frames_run((int64_t)(uintptr_t)root, ordered_step, 24);
    assert(entered == count && left == count);
    assert(links_observed == (links ? count - 1 : 0));
    if (region) {
        assert(seen_region_scope_used(scope) == regional_before);
        seen_region_scope_exit(scope);
    }
    assert(seen_link_live_count() == live_before);
    if (seen_memory_used_bytes() != baseline)
        fprintf(stderr, "drop frame baseline count=%lld links=%d region=%d before=%lld after=%lld\n",
            (long long)count, links, region, (long long)baseline,
            (long long)seen_memory_used_bytes());
    assert(seen_memory_used_bytes() == baseline);
}
typedef struct { int64_t digit, dropped; } RegionMark;
typedef struct RegionOrderNode {
    struct RegionOrderNode* next;
    RegionMark* prefix;
    RegionMark* suffix;
    int64_t body;
} RegionOrderNode;
static int64_t region_sequence;
static void record_region(int64_t digit) { region_sequence = region_sequence * 10 + digit; }
static RegionMark* region_mark(int64_t digit) {
    RegionMark* mark = seen_value_try_malloc(sizeof(*mark));
    assert(mark);
    *mark = (RegionMark){digit, 0};
    return mark;
}
static void region_mark_drop(int64_t owner);
static void region_mark_body(int64_t owner) {
    RegionMark* mark = (RegionMark*)(uintptr_t)owner;
    if (!seen_region_inline_begin_cleanup(mark, region_mark_drop)) return;
    assert(mark->dropped++ == 0);
    record_region(mark->digit);
    seen_checked_free(mark, sizeof(*mark));
}
static void region_mark_drop(int64_t owner) {
    RegionMark* mark = (RegionMark*)(uintptr_t)owner;
    if (seen_region_defer_drop(mark, region_mark_body)) return;
    region_mark_body(owner);
}
static void region_node_drop(int64_t owner);
static void region_node_body(int64_t owner);
static void region_node_step(int64_t owner, void* worklist, void* opaque) {
    RegionOrderNode* node = (RegionOrderNode*)(uintptr_t)owner;
    int64_t* state = opaque;
    assert(seen_region_owns(state) == 0);
    if (!state[0]) {
        if (!seen_region_inline_begin_cleanup(node, region_node_drop)) {
            seen_drop_frames_finish(worklist);
            return;
        }
        record_region(node->body);
        region_mark_drop((int64_t)(uintptr_t)node->prefix);
        RegionOrderNode* next = node->next;
        node->next = NULL;
        state[0] = 1;
        if (next && !seen_region_defer_drop(next, region_node_body))
            seen_drop_frames_push(worklist, (int64_t)(uintptr_t)next, region_node_step, 8);
        return;
    }
    region_mark_drop((int64_t)(uintptr_t)node->suffix);
    seen_checked_free(node, sizeof(*node));
    seen_drop_frames_finish(worklist);
}
static void region_node_body(int64_t owner) {
    seen_drop_frames_run(owner, region_node_step, 8);
}
static void region_node_drop(int64_t owner) {
    RegionOrderNode* node = (RegionOrderNode*)(uintptr_t)owner;
    if (seen_region_defer_drop(node, region_node_body)) return;
    region_node_body(owner);
}
static void run_regional_order(bool outside_suffix) {
    void* outer = seen_region_scope_enter(128, 0);
    RegionMark* suffix = outside_suffix ? region_mark(6) : NULL;
    void* inner = seen_region_scope_enter(128, 0);
    RegionMark* unrelated = region_mark(7);
    RegionOrderNode* root = seen_value_try_malloc(sizeof(*root));
    RegionOrderNode* child = seen_value_try_malloc(sizeof(*child));
    assert(root && child);
    *root = (RegionOrderNode){child, region_mark(2),
        suffix ? suffix : region_mark(6), 1};
    *child = (RegionOrderNode){root, region_mark(4), region_mark(5), 3};
    region_sequence = 0;
    region_mark_drop((int64_t)(uintptr_t)unrelated);
    region_mark_drop((int64_t)(uintptr_t)root->prefix);
    region_node_drop((int64_t)(uintptr_t)child);
    region_node_drop((int64_t)(uintptr_t)root);
    region_node_drop((int64_t)(uintptr_t)root); /* repeated queued alias */
    assert(region_sequence == 0 && root->next == child && suffix == (outside_suffix ? root->suffix : NULL));
    seen_region_scope_exit(inner);
    if (outside_suffix) {
        assert(region_sequence == 123457 && suffix->dropped == 0);
    } else {
        assert(region_sequence == 1234567);
    }
    seen_region_scope_exit(outer);
    assert(region_sequence == (outside_suffix ? 1234576 : 1234567));
}
/* Partial inline fields in an outside heap child are kept by the actual
 * root region. Allocation release must forget those records even when the
 * pool/Link allocator immediately reuses the same payload address. */
typedef struct { RegionMark first, second; } OutsideChild;
typedef struct { OutsideChild* child; int route; } OutsideRoot;
static int outside_drops;
static void outside_inline_drop(int64_t value) {
    RegionMark* mark = (RegionMark*)(uintptr_t)value;
    if (!seen_region_inline_begin_cleanup(mark, outside_inline_drop)) return;
    assert(mark->dropped++ == 0);
    ++outside_drops;
}
static OutsideChild* outside_child_alloc(int route) {
    int64_t outside = seen_region_outside_begin();
    OutsideChild* child = route == 0 ? seen_try_malloc(sizeof(*child))
        : route == 1 ? seen_pool_alloc(sizeof(*child))
        : route == 2 ? seen_inline_storage_alloc(sizeof(*child), 64)
        : seen_link_alloc(sizeof(*child));
    seen_region_outside_end(outside);
    assert(child && !seen_region_owns(child));
    *child = (OutsideChild){{0, 0}, {2, 0}};
    return child;
}
static void outside_child_free(OutsideChild* child, int route) {
    if (route == 0) seen_checked_free(child, sizeof(*child));
    else if (route == 1) seen_pool_free(child, sizeof(*child));
    else if (route == 2) seen_inline_storage_free(child, sizeof(*child), 64);
    else seen_link_free(child);
}
static void outside_root_body(int64_t value) {
    OutsideRoot* root = (OutsideRoot*)(uintptr_t)value;
    outside_inline_drop((int64_t)(uintptr_t)&root->child->first);
    outside_inline_drop((int64_t)(uintptr_t)&root->child->second);
    outside_child_free(root->child, root->route);
    root->child = NULL;
}
static void run_outside_inline_places(int route) {
    OutsideChild* child = outside_child_alloc(route);
    void* scope = seen_region_scope_enter(128, 0);
    OutsideRoot* root = seen_value_try_malloc(sizeof(*root));
    assert(root);
    *root = (OutsideRoot){child, route};
    outside_drops = 0;
    outside_inline_drop((int64_t)(uintptr_t)&child->first);
    seen_region_inline_set_live_for_owner(root, child, &child->first, outside_inline_drop, 0);
    assert(!seen_region_inline_live(&child->first, outside_inline_drop));
    assert(seen_region_inline_live(&child->second, outside_inline_drop));
    seen_region_inline_set_live_for_owner(root, child, &child->first, outside_inline_drop, 1);
    assert(seen_region_inline_live(&child->first, outside_inline_drop));
    seen_region_inline_set_live_for_owner(root, child, &child->first, outside_inline_drop, 0);
    assert(seen_region_defer_drop(root, outside_root_body));
    seen_region_scope_exit(scope);
    assert(outside_drops == 2 && seen_route_external_inline_count_tls == 0);

    scope = seen_region_scope_enter(128, 0);
    root = seen_value_try_malloc(sizeof(*root));
    assert(root);
    int64_t steady = 0;
    for (int i = 0; i < 100; ++i) {
        child = outside_child_alloc(route);
        seen_region_inline_set_live_for_owner(root, child, &child->first, outside_inline_drop, 0);
        assert(!seen_region_inline_live(&child->first, outside_inline_drop));
        assert(((SeenRouteRegion*)scope)->inline_place_count == 1);
        if (i == 0) steady = seen_region_scope_used(scope);
        else assert(seen_region_scope_used(scope) == steady);
        void* old = child;
        outside_child_free(child, route);
        assert(seen_region_inline_live(old, outside_inline_drop));
        assert(((SeenRouteRegion*)scope)->inline_place_count == 0);
        assert(seen_route_external_inline_count_tls == 0);
        child = outside_child_alloc(route);
        if (route == 1 || route == 3) assert(child == old);
        assert(seen_region_inline_live(&child->first, outside_inline_drop));
        outside_child_free(child, route);
    }
    seen_region_scope_exit(scope);
}
static void outside_empty_drop(int64_t value) { (void)value; }
static void run_inline_allocation_end_identity(int route) {
    OutsideChild* child = outside_child_alloc(route);
    OutsideChild* adjacent = outside_child_alloc(route);
    void* scope = seen_region_scope_enter(128, 0);
    void* root = seen_value_try_malloc(8);
    // A zero-sized logical field can start one past its owner's bytes.
    void* end = (unsigned char*)child + sizeof(*child);
    seen_region_inline_set_live_for_owner(root, child, end, outside_empty_drop, 0);
    seen_region_inline_set_live_for_owner(root, adjacent, &adjacent->first, outside_inline_drop, 0);
    assert(!seen_region_inline_live(end, outside_empty_drop));
    outside_child_free(child, route);
    assert(seen_region_inline_live(end, outside_empty_drop));
    assert(!seen_region_inline_live(&adjacent->first, outside_inline_drop));
    outside_child_free(adjacent, route);
    assert(seen_route_external_inline_count_tls == 0);
    seen_region_scope_exit(scope);
}
static void run_large_link_inline_identity(void) {
    int64_t before = seen_link_live_count();
    void* child = seen_link_alloc(65536);
    void* scope = seen_region_scope_enter(128, 0);
    void* root = seen_value_try_malloc(8);
    void* end = (unsigned char*)child + 65536;
    seen_region_inline_set_live_for_owner(root, child, end, outside_empty_drop, 0);
    assert(!seen_region_inline_live(end, outside_empty_drop));
    // Dedicated large segments have different geometry from small slots.
    // Invalidation uses the actual allocation base, not a class-index size.
    seen_link_free(child);
    assert(seen_region_inline_live(end, outside_empty_drop));
    assert(seen_route_external_inline_count_tls == 0);
    seen_region_scope_exit(scope);
    assert(seen_link_live_count() == before);
}
static int64_t consume_pool_release(void* context, int64_t event,
    uint64_t old, uint64_t current, int64_t bytes, int64_t kind) {
    (void)old; (void)current; (void)bytes; (void)kind;
    if (event != 4) return 0;
    ++*(int*)context;
    return 1;
}
static void run_observed_inline_release(void) {
    OutsideChild* child = outside_child_alloc(1);
    void* scope = seen_region_scope_enter(128, 0);
    void* root = seen_value_try_malloc(8);
    seen_region_inline_set_live_for_owner(root, child, &child->first, outside_inline_drop, 0);
    int consumed = 0;
    assert(seen_allocation_observer_install(&consumed,
        (uint64_t)(uintptr_t)consume_pool_release));
    seen_pool_free(child, sizeof(*child));
    assert(consumed == 1 && seen_region_inline_live(&child->first, outside_inline_drop));
    assert(seen_allocation_observer_remove(&consumed));
    // Observer consumed the logical release; backing storage was retained.
    seen_pool_free(child, sizeof(*child));
    seen_region_scope_exit(scope);
    assert(seen_route_external_inline_count_tls == 0);
}
static void run_inline_owner_precedence(void) {
    void* outer = seen_region_scope_enter(128, 0);
    RegionMark* mark = region_mark(1);
    void* inner = seen_region_scope_enter(128, 0);
    void* root = seen_value_try_malloc(8);
    seen_region_inline_set_live_for_owner(root, mark, mark, outside_inline_drop, 0);
    assert(!seen_region_inline_live(mark, outside_inline_drop));
    assert(((SeenRouteRegion*)inner)->inline_place_count == 0);
    seen_region_scope_exit(inner);
    assert(!seen_region_inline_live(mark, outside_inline_drop));
    seen_region_scope_exit(outer);
    assert(seen_route_external_inline_count_tls == 0);
}
int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--overflow") == 0) {
        seen_drop_frames_run(1, ordered_step, INT64_MAX);
        return 99;
    }
    if (argc > 1 && strcmp(argv[1], "--limit") == 0) {
        DropNode* root = make_nodes(1024, false);
        expected_count = 1024;
        seen_memory_set_limit_bytes(seen_memory_used_bytes() + seen_memory_reserved_bytes());
        seen_drop_frames_run((int64_t)(uintptr_t)root, ordered_step, 24);
        return 99;
    }
    /* Link arenas intentionally retain reusable slabs. Warm their maximum
     * test geometry before taking exact per-operation allocation baselines. */
    int64_t initial_live = seen_link_live_count();
    DropNode* warm = make_nodes(30000, true);
    while (warm) {
        DropNode* next = warm->next;
        seen_link_free(warm);
        warm = next;
    }
    assert(seen_link_live_count() == initial_live);
    for (int route = 0; route < 4; ++route) {
        run_outside_inline_places(route);
        run_inline_allocation_end_identity(route);
    }
    run_inline_owner_precedence();
    run_observed_inline_release();
    run_large_link_inline_identity();
    run_regional_order(false);
    run_regional_order(true);
    int64_t region_baseline = seen_memory_used_bytes();
    for (int i = 0; i < 50; ++i) {
        for (int route = 0; route < 4; ++route) run_outside_inline_places(route);
        run_inline_owner_precedence();
        run_regional_order(false);
        run_regional_order(true);
        assert(seen_memory_used_bytes() == region_baseline);
    }
    run_ordered(1, false, false);
    run_ordered(128, true, false);
    run_ordered(30000, false, false);
    run_ordered(30000, true, true);
    for (int i = 0; i < 50; ++i) run_ordered(256, false, true);
    puts("PASS: scoped drop frames preserve order, live parents, flags, regions and Link");
    return 0;
}
