// Micro-benchmark for the link runtime (informational, no thresholds).
// Reports nanoseconds per operation for the link check, pins, link
// allocation and the ordinary allocation entry points. Build with
// -DSEEN_LINK_BENCH_BASELINE against a runtime without seen_link.c to
// measure the ordinary allocators before the routing test was added.

#include "seen_runtime.h"
#ifndef SEEN_LINK_BENCH_BASELINE
#include "seen_link.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void* seen_pool_alloc(int64_t size);
void seen_pool_free(void* ptr, int64_t size);

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static volatile int64_t sink;
#define KEEP(pointer) __asm__ volatile("" : : "g"(pointer) : "memory")

// Best of several rounds, to shed scheduler noise.
#define BENCH(label, iterations, body)                                  \
    do {                                                                \
        double best = 1e30;                                             \
        for (int round = 0; round < 7; round++) {                       \
            double start = now_ns();                                    \
            for (int64_t i = 0; i < (iterations); i++) { body; }        \
            double each = (now_ns() - start) / (double)(iterations);    \
            if (each < best) best = each;                               \
        }                                                               \
        printf("%-46s %8.2f ns/op\n", label, best);                     \
    } while (0)

typedef struct Node { int64_t value; int64_t next; int64_t pad[4]; } Node;

int main(int argc, char** argv) {
    seen_runtime_init(argc, argv);
    enum { N = 1 << 16 };
    const int64_t iterations = 20 * 1000 * 1000;

    BENCH("seen_pool_alloc(48)+seen_pool_free", iterations, {
        void* p = seen_pool_alloc(48); KEEP(p); seen_pool_free(p, 48);
    });
    BENCH("seen_checked_malloc(256)+free", iterations / 4, {
        void* p = seen_checked_malloc(256); KEEP(p);
        seen_memory_release_bytes(256); free(p);
    });
    static void* batch[N];
    BENCH("seen_pool_alloc(48) x65536 then free", 64, {
        for (int k = 0; k < N; k++) batch[k] = seen_pool_alloc(48);
        for (int k = 0; k < N; k++) seen_pool_free(batch[k], 48);
    });

#ifndef SEEN_LINK_BENCH_BASELINE
    BENCH("seen_link_alloc(48)+seen_link_free", iterations, {
        void* p = seen_link_alloc(48); KEEP(p); seen_link_free(p);
    });
    BENCH("seen_link_alloc(48) x65536 then free", 64, {
        for (int k = 0; k < N; k++) batch[k] = seen_link_alloc(48);
        for (int k = 0; k < N; k++) seen_link_free(batch[k]);
    });

    static int64_t links[N];
    static Node* nodes[N];
    for (int k = 0; k < N; k++) {
        nodes[k] = (Node*)seen_link_alloc(sizeof(Node));
        nodes[k]->value = k;
        links[k] = seen_link_make(nodes[k]);
    }
    // Field read through a raw pointer: the cost a check is added to.
    BENCH("field read, raw pointer (baseline)", iterations, {
        Node* node = nodes[i & (N - 1)]; KEEP(node);
        sink += node->value;
    });
    // The sequence the compiler inlines: mask, shift, i16 load, compare.
    BENCH("field read through link, inline check", iterations, {
        int64_t link = links[i & (N - 1)]; KEEP(link);
        Node* node = (Node*)(uintptr_t)((uint64_t)link & SEEN_LINK_ADDRESS_MASK);
        uint16_t generation;
        memcpy(&generation, (char*)node - 8, 2);
        if (__builtin_expect(generation != (uint16_t)((uint64_t)link >> 48), 0)) {
            seen_link_panic_stale(link);
        }
        sink += node->value;
    });
    BENCH("field read through link, seen_link_check()", iterations, {
        int64_t link = links[i & (N - 1)]; KEEP(link);
        Node* node = (Node*)seen_link_check(link);
        sink += node->value;
    });
    BENCH("seen_link_is_alive()", iterations, {
        sink += seen_link_is_alive(links[i & (N - 1)]);
    });
    BENCH("pin_shared + release_shared", iterations, {
        void* node = seen_link_pin_shared(links[i & (N - 1)]);
        seen_link_release_shared(node);
    });
    BENCH("pin_exclusive + release_exclusive", iterations, {
        void* node = seen_link_pin_exclusive(links[i & (N - 1)]);
        seen_link_release_exclusive(node);
    });
    for (int k = 0; k < N; k++) seen_link_free(nodes[k]);

    // Allocation inside a routed region (bump) and region enter/exit.
    BENCH("region: seen_pool_alloc(48) x65536 + exit", 64, {
        void* region = seen_region_scope_enter(0, 0);
        for (int k = 0; k < N; k++) batch[k] = seen_pool_alloc(48);
        seen_region_scope_exit(region);
    });
    BENCH("region: enter + exit (empty)", iterations / 20, {
        void* region = seen_region_scope_enter(0, 0); KEEP(region);
        seen_region_scope_exit(region);
    });
    // Release test while a region is live but the pointer is on the heap.
    {
        void* region = seen_region_scope_enter(0, 0);
        int64_t token = seen_region_outside_begin();
        BENCH("heap pool alloc+free while a region is live", iterations, {
            void* p = seen_pool_alloc(48); KEEP(p); seen_pool_free(p, 48);
        });
        seen_region_outside_end(token);
        seen_region_scope_exit(region);
    }
#endif
    return (int)(sink & 0);
}
