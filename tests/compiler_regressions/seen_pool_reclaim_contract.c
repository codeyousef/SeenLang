// Contract test for returning freed memory to the operating system (0.24
// WP-2), built against the whole runtime (seen_runtime.c + seen_region.c)
// without AddressSanitizer (ASan builds keep poisoned pages and never purge)
// by tests/misc_root_tests/seen_link_runtime_abi.sh.
//
// It checks behaviour a program can observe:
//   1. after a large burst of pool objects is released, resident memory
//      returns to near where it started;
//   2. when only a sparse few objects of the burst stay live, the empty pages
//      around them are returned, the survivors keep their contents, and new
//      allocations never overlap a survivor;
//   3. a region's chunks are returned once the thread leaves its outermost
//      region, and a nested region does not purge its parent's memory;
//   4. allocate/release ping-pong of one small object does not shrink the
//      pool on every release (the slab stays warm);
//   5. threads that build and release bursts at the same time, so trims run
//      while other threads allocate, never lose or corrupt a live object.
// Under ThreadSanitizer resident memory includes shadow memory, so only the
// content checks run there.

#include "seen_runtime.h"
#include "seen_link.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void* seen_pool_alloc(int64_t size);
void seen_pool_free(void* ptr, int64_t size);

static int checks_run;

#define CHECK(condition)                                                        \
    do {                                                                        \
        checks_run++;                                                           \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

#define OBJECT_BYTES 32
#define OBJECTS 262144 /* 8 MiB of 32-byte slots */
#define KEEP_EVERY 1024 /* one survivor per 32 KiB */
#define THREADS 4
#define THREAD_OBJECTS 32768
#define THREAD_ROUNDS 6

#if defined(__SANITIZE_THREAD__)
#define RSS_CHECKS 0
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define RSS_CHECKS 0
#endif
#endif
#ifndef RSS_CHECKS
#define RSS_CHECKS 1
#endif
#define CHECK_RSS(condition) do { if (RSS_CHECKS) CHECK(condition); } while (0)

// Resident set size in KiB, from /proc/self/statm.
static long rss_kb(void) {
    int fd = open("/proc/self/statm", O_RDONLY);
    if (fd < 0) return -1;
    char buf[128];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    long size = 0, resident = 0;
    if (sscanf(buf, "%ld %ld", &size, &resident) != 2) return -1;
    return resident * (sysconf(_SC_PAGESIZE) / 1024);
}

static void fill(uint64_t* object, uint64_t tag) {
    for (int i = 0; i < OBJECT_BYTES / 8; i++) object[i] = tag * 4 + (uint64_t)i;
}

static int holds(const uint64_t* object, uint64_t tag) {
    for (int i = 0; i < OBJECT_BYTES / 8; i++) {
        if (object[i] != tag * 4 + (uint64_t)i) return 0;
    }
    return 1;
}

static uint64_t** objects;
static uint64_t** again_storage;

static void allocate_burst(uint64_t tag_base) {
    for (int i = 0; i < OBJECTS; i++) {
        objects[i] = seen_pool_alloc(OBJECT_BYTES);
        CHECK(objects[i] != NULL);
        fill(objects[i], tag_base + (uint64_t)i);
    }
}

static void burst_returns_memory(void) {
    long before = rss_kb();
    allocate_burst(1);
    long peak = rss_kb();
    CHECK_RSS(peak - before >= 6 * 1024);
    for (int i = 0; i < OBJECTS; i++) seen_pool_free(objects[i], OBJECT_BYTES);
    long after = rss_kb();
    fprintf(stderr, "burst: before=%ld peak=%ld after=%ld KiB\n", before, peak, after);
    CHECK_RSS(after - before <= 512);
}

static void sparse_survivors_keep_contents(void) {
    long before = rss_kb();
    allocate_burst(1000000);
    for (int i = 0; i < OBJECTS; i++) {
        if (i % KEEP_EVERY != 0) {
            seen_pool_free(objects[i], OBJECT_BYTES);
            objects[i] = NULL;
        }
    }
    long sparse = rss_kb();
    fprintf(stderr, "sparse: before=%ld after=%ld KiB\n", before, sparse);
    // Each survivor keeps the one page it lives on; everything else goes.
    long survivor_pages_kb = (OBJECTS / KEEP_EVERY) * (sysconf(_SC_PAGESIZE) / 1024);
    CHECK_RSS(sparse - before <= survivor_pages_kb + 512);
    for (int i = 0; i < OBJECTS; i += KEEP_EVERY) {
        CHECK(holds(objects[i], 1000000 + (uint64_t)i));
    }
    // Reallocate the burst. Every new slot must be distinct from every
    // survivor, and writing it must leave the survivors intact.
    uint64_t** again = again_storage;
    for (int i = 0; i < OBJECTS; i++) {
        again[i] = seen_pool_alloc(OBJECT_BYTES);
        CHECK(again[i] != NULL);
        fill(again[i], 5000000 + (uint64_t)i);
    }
    for (int i = 0; i < OBJECTS; i += KEEP_EVERY) {
        CHECK(holds(objects[i], 1000000 + (uint64_t)i));
    }
    for (int i = 0; i < OBJECTS; i++) {
        CHECK(holds(again[i], 5000000 + (uint64_t)i));
        seen_pool_free(again[i], OBJECT_BYTES);
    }
    for (int i = 0; i < OBJECTS; i += KEEP_EVERY) {
        seen_pool_free(objects[i], OBJECT_BYTES);
    }
    long after = rss_kb();
    CHECK_RSS(after - before <= 512);
}

static void region_chunks_returned_after_outermost_exit(void) {
    long before = rss_kb();
    void* outer = seen_region_scope_enter(65536, 1);
    char* outer_block = seen_pool_alloc(4096);
    CHECK(outer_block != NULL);
    memset(outer_block, 0x5a, 4096);
    for (int round = 0; round < 4; round++) {
        void* inner = seen_region_scope_enter(65536, 1);
        for (int i = 0; i < 2048; i++) {
            char* block = seen_pool_alloc(4096);
            CHECK(block != NULL);
            memset(block, round + 1, 4096);
        }
        seen_region_scope_exit(inner);
        // Leaving a nested region keeps the outer region's memory intact.
        for (int i = 0; i < 4096; i++) CHECK(outer_block[i] == 0x5a);
    }
    seen_region_scope_exit(outer);
    long after = rss_kb();
    fprintf(stderr, "region: before=%ld after=%ld KiB\n", before, after);
    CHECK_RSS(after - before <= 512);
}

static void ping_pong_stays_warm(void) {
    // A single object allocated and released over and over reuses one slot;
    // the slab is never purged because it never leaves the fast path.
    void* first = seen_pool_alloc(48);
    CHECK(first != NULL);
    seen_pool_free(first, 48);
    for (int i = 0; i < 100000; i++) {
        void* p = seen_pool_alloc(48);
        CHECK(p == first);
        memset(p, i & 0xff, 48);
        seen_pool_free(p, 48);
    }
}

static void* thread_bursts(void* arg) {
    uint64_t base = (uint64_t)(uintptr_t)arg * 100000000u;
    uint64_t** mine = calloc(THREAD_OBJECTS, sizeof(*mine));
    if (!mine) return (void*)1;
    for (int round = 0; round < THREAD_ROUNDS; round++) {
        uint64_t tag = base + (uint64_t)round * 1000000u;
        for (int i = 0; i < THREAD_OBJECTS; i++) {
            mine[i] = seen_pool_alloc(OBJECT_BYTES);
            if (!mine[i]) return (void*)1;
            fill(mine[i], tag + (uint64_t)i);
        }
        // Release all but a sparse few, check the survivors, then the rest.
        for (int i = 0; i < THREAD_OBJECTS; i++) {
            if (!holds(mine[i], tag + (uint64_t)i)) return (void*)1;
            if (i % 512 != 0) seen_pool_free(mine[i], OBJECT_BYTES);
        }
        for (int i = 0; i < THREAD_OBJECTS; i += 512) {
            if (!holds(mine[i], tag + (uint64_t)i)) return (void*)1;
            seen_pool_free(mine[i], OBJECT_BYTES);
        }
    }
    free(mine);
    return NULL;
}

static void concurrent_bursts_keep_contents(void) {
    pthread_t threads[THREADS];
    for (int t = 0; t < THREADS; t++) {
        CHECK(pthread_create(&threads[t], NULL, thread_bursts,
                             (void*)(uintptr_t)(t + 1)) == 0);
    }
    for (int t = 0; t < THREADS; t++) {
        void* result = (void*)1;
        CHECK(pthread_join(threads[t], &result) == 0);
        CHECK(result == NULL);
    }
}

int main(void) {
#if !defined(__linux__)
    puts("SKIP: pool reclaim contract is Linux-only");
    return 0;
#else
    objects = calloc(OBJECTS, sizeof(*objects));
    CHECK(objects != NULL);
    // Make the bookkeeping arrays resident now, not during a measurement.
    memset(objects, 0xff, OBJECTS * sizeof(*objects));
    again_storage = calloc(OBJECTS, sizeof(*again_storage));
    CHECK(again_storage != NULL);
    memset(again_storage, 0xff, OBJECTS * sizeof(*again_storage));
    // Warm the allocator and libc so the baselines below are stable.
    seen_pool_free(seen_pool_alloc(OBJECT_BYTES), OBJECT_BYTES);
    (void)rss_kb();
    burst_returns_memory();
    sparse_survivors_keep_contents();
    region_chunks_returned_after_outermost_exit();
    ping_pong_stays_warm();
    concurrent_bursts_keep_contents();
    free(again_storage);
    free(objects);
    printf("PASS: pool reclaim contract (%d checks)\n", checks_run);
    return 0;
#endif
}
