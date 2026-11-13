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
    run_ordered(1, false, false);
    run_ordered(128, true, false);
    run_ordered(30000, false, false);
    run_ordered(30000, true, true);
    for (int i = 0; i < 50; ++i) run_ordered(256, false, true);
    puts("PASS: scoped drop frames preserve order, live parents, flags, regions and Link");
    return 0;
}
