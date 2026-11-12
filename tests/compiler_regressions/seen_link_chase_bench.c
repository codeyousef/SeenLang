// Pointer-chase benchmark (informational, no thresholds): walk a 1M-node
// singly linked list of 16-byte nodes {value, next} in allocation order and
// in shuffled order, through
//   - indices into one contiguous array with a bounds check (what Rust code
//     writes instead of references: Vec<Node> + usize),
//   - plain pointers to seen_pool_alloc(16) objects (an unchecked reference),
//   - links to seen_link_alloc(16) objects with the inline generation check
//     the compiler emits.
// Reports ns per hop, best of several rounds.

#include "seen_runtime.h"
#include "seen_link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__linux__)
#include <inttypes.h>
#include <sys/prctl.h>
#endif

void* seen_pool_alloc(int64_t size);

#ifndef CHASE_SHIFT
#define CHASE_SHIFT 20
#endif
enum { N = 1 << CHASE_SHIFT, ROUNDS = 7 };

typedef struct IndexNode { int64_t value; int64_t next; } IndexNode;
typedef struct PtrNode { int64_t value; struct PtrNode* next; } PtrNode;
// Same footprint as a link slot (24 bytes), no check: separates the cost of
// the extra 8 bytes per node from the cost of the generation check.
typedef struct Ptr24Node { int64_t value; struct Ptr24Node* next; int64_t pad; } Ptr24Node;
typedef struct LinkNode { int64_t value; int64_t next; } LinkNode;

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
static uint64_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

// order[k] is the k-th node visited.
static void make_order(int64_t* order, int shuffled) {
    for (int64_t i = 0; i < N; i++) order[i] = i;
    if (!shuffled) return;
    for (int64_t i = N - 1; i > 0; i--) {
        int64_t j = (int64_t)(rng_next() % (uint64_t)(i + 1));
        int64_t t = order[i]; order[i] = order[j]; order[j] = t;
    }
}

static __attribute__((noinline)) int64_t walk_index(const IndexNode* nodes, int64_t start) {
    int64_t sum = 0;
    int64_t at = start;
    while (at >= 0) {
        if (__builtin_expect((uint64_t)at >= (uint64_t)N, 0)) abort();   // bounds check
        sum += nodes[at].value;
        at = nodes[at].next;
    }
    return sum;
}

static __attribute__((noinline)) int64_t walk_ptr(const PtrNode* node) {
    int64_t sum = 0;
    while (node) {
        sum += node->value;
        node = node->next;
    }
    return sum;
}

static __attribute__((noinline)) int64_t walk_ptr24(const Ptr24Node* node) {
    int64_t sum = 0;
    while (node) {
        sum += node->value;
        node = node->next;
    }
    return sum;
}

static __attribute__((noinline)) int64_t walk_link(int64_t link) {
    int64_t sum = 0;
    while (link) {
        LinkNode* node = (LinkNode*)(uintptr_t)((uint64_t)link & SEEN_LINK_ADDRESS_MASK);
        uint16_t generation;
        memcpy(&generation, (const char*)node - 8, sizeof(generation));
        if (__builtin_expect(generation != (uint16_t)((uint64_t)link >> 48), 0)) {
            seen_link_panic_stale(link);
        }
        sum += node->value;
        link = node->next;
    }
    return sum;
}

#define TIME_WALK(label, expr)                                              \
    do {                                                                    \
        double best = 1e30;                                                 \
        int64_t result = 0;                                                 \
        for (int round = 0; round < ROUNDS; round++) {                      \
            double start = now_ns();                                        \
            result = (expr);                                                \
            double each = (now_ns() - start) / (double)N;                   \
            if (each < best) best = each;                                   \
        }                                                                   \
        if (result != expected) { fprintf(stderr, "bad sum\n"); exit(1); }  \
        printf("%-34s %6.2f ns/hop\n", label, best);                        \
    } while (0)

// Linux: total size and huge-page-backed kB of the mappings that hold the
// first and last of `count` objects (THP coverage of the walked memory).
static void report_thp(const char* label, void** objects, int64_t count) {
#if defined(__linux__)
    uintptr_t low = (uintptr_t)objects[0], high = (uintptr_t)objects[0];
    for (int64_t i = 0; i < count; i++) {
        uintptr_t a = (uintptr_t)objects[i];
        if (a < low) low = a;
        if (a > high) high = a;
    }
    FILE* f = fopen("/proc/self/smaps", "r");
    if (!f) return;
    char line[512];
    int inside = 0;
    long size_kb = 0, huge_kb = 0, value = 0;
    while (fgets(line, sizeof line, f)) {
        uintptr_t start, end;
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " ", &start, &end) == 2 && strchr(line, '-') < strchr(line, ' ')) {
            inside = end > low && start <= high;
            continue;
        }
        if (!inside) continue;
        if (sscanf(line, "Size: %ld kB", &value) == 1) size_kb += value;
        else if (sscanf(line, "AnonHugePages: %ld kB", &value) == 1) huge_kb += value;
    }
    fclose(f);
    printf("%-34s %ld kB mapped, %ld kB on huge pages (%.0f%%)\n", label, size_kb, huge_kb,
        size_kb ? 100.0 * huge_kb / size_kb : 0.0);
#else
    (void)label; (void)objects; (void)count;
#endif
}

int main(int argc, char** argv) {
    seen_runtime_init(argc, argv);
#if defined(__linux__) && defined(PR_SET_THP_DISABLE)
    // CHASE_NO_THP=1 simulates a machine that grants no transparent huge
    // pages (fragmented memory or THP disabled).
    if (getenv("CHASE_NO_THP")) prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0);
#endif
    int64_t* order = malloc(sizeof(int64_t) * N);
    IndexNode* index_nodes = malloc(sizeof(IndexNode) * N);
    PtrNode** ptr_nodes = malloc(sizeof(PtrNode*) * N);
    LinkNode** link_nodes = malloc(sizeof(LinkNode*) * N);
    Ptr24Node** ptr24_nodes = malloc(sizeof(Ptr24Node*) * N);
    if (!order || !index_nodes || !ptr_nodes || !link_nodes || !ptr24_nodes) return 1;
    for (int64_t i = 0; i < N; i++) {
        ptr_nodes[i] = (PtrNode*)seen_pool_alloc(sizeof(PtrNode));
        link_nodes[i] = (LinkNode*)seen_link_alloc(sizeof(LinkNode));
        ptr24_nodes[i] = (Ptr24Node*)seen_pool_alloc(sizeof(Ptr24Node));
        ptr24_nodes[i]->value = i;
        index_nodes[i].value = ptr_nodes[i]->value = link_nodes[i]->value = i;
    }
    const int64_t expected = (int64_t)N * (N - 1) / 2;
    printf("link stride: %td bytes\n", (char*)link_nodes[1] - (char*)link_nodes[0]);
    report_thp("THP: link nodes", (void**)link_nodes, N);
    report_thp("THP: pool nodes", (void**)ptr_nodes, N);
    for (int shuffled = 0; shuffled <= 1; shuffled++) {
        make_order(order, shuffled);
        for (int64_t k = 0; k < N; k++) {
            int64_t i = order[k];
            int last = k == N - 1;
            index_nodes[i].next = last ? -1 : order[k + 1];
            ptr_nodes[i]->next = last ? NULL : ptr_nodes[order[k + 1]];
            link_nodes[i]->next = last ? 0 : seen_link_make(link_nodes[order[k + 1]]);
            ptr24_nodes[i]->next = last ? NULL : ptr24_nodes[order[k + 1]];
        }
        printf("-- %s order, %d nodes\n", shuffled ? "shuffled" : "allocation", N);
        TIME_WALK("Vec<Node> + index (Rust baseline)", walk_index(index_nodes, order[0]));
        TIME_WALK("plain pointer (pool, unchecked)", walk_ptr(ptr_nodes[order[0]]));
        TIME_WALK("plain pointer, 24-byte nodes", walk_ptr24(ptr24_nodes[order[0]]));
        TIME_WALK("link (checked)", walk_link(seen_link_make(link_nodes[order[0]])));
    }
    return 0;
}
