// Contract test for seen_runtime/seen_link.c built on its own (no Seen
// runtime): link allocation, stale detection, generation retirement,
// pin/release conflicts, panics, thread hand-over and the region routing
// core. Built with -fsanitize=address and -fsanitize=undefined by
// tests/misc_root_tests/seen_link_runtime_abi.sh.

#include "seen_link.h"

#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks_run;

#define CHECK(condition)                                                        \
    do {                                                                        \
        checks_run++;                                                           \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

// ---------------------------------------------------------------------------
// Panic capture: the hook records the code and jumps back to the test.
// ---------------------------------------------------------------------------

static jmp_buf panic_jump;
static char panic_code[32];
static char panic_message[256];

static void capture_panic(const char* code, const char* message) {
    snprintf(panic_code, sizeof(panic_code), "%s", code);
    snprintf(panic_message, sizeof(panic_message), "%s", message);
    longjmp(panic_jump, 1);
}

// Evaluates `statement`; true when it panicked with `code`.
#define PANICS_WITH(code, statement)                                  \
    (panic_code[0] = 0,                                               \
     (setjmp(panic_jump) == 0 ? ((void)(statement), 0) : 1) &&        \
         strcmp(panic_code, (code)) == 0)

typedef struct Node {
    int64_t value;
    int64_t next;   // Link<Node>?
    int64_t prev;   // Link<Node>?
} Node;

static uint16_t header_generation(void* object) {
    uint16_t generation;
    memcpy(&generation, (char*)object + SEEN_LINK_GENERATION_OFFSET, sizeof(generation));
    return generation;
}

// The exact sequence the compiler inlines for an instant check.
static inline void* inline_check(int64_t link) {
    uintptr_t address = (uintptr_t)((uint64_t)link & SEEN_LINK_ADDRESS_MASK);
    uint16_t generation;
    memcpy(&generation, (char*)address - 8, sizeof(generation));
    if (generation != (uint16_t)((uint64_t)link >> 48)) seen_link_panic_stale(link);
    return (void*)address;
}

static void test_abi_constants(void) {
    CHECK(seen_link_abi_version() == SEEN_LINK_ABI_VERSION);
    CHECK(seen_link_abi_encoding() == SEEN_LINK_ENCODING_PACKED48);
    CHECK(sizeof(SeenLinkHeader) == SEEN_LINK_HEADER_BYTES);
    CHECK(offsetof(SeenLinkHeader, generation) == 0);
    CHECK(offsetof(SeenLinkHeader, pins) == 2);
    CHECK(offsetof(SeenLinkHeader, owner_index) == 4);
}

static void test_allocation_and_links(void) {
    int64_t live_before = seen_link_live_count();
    Node* a = (Node*)seen_link_alloc(sizeof(Node));
    Node* b = (Node*)seen_link_alloc(sizeof(Node));
    CHECK(a != NULL && b != NULL && a != b);
    CHECK(((uintptr_t)a & (SEEN_LINK_OBJECT_ALIGNMENT - 1)) == 0);
    CHECK(((uintptr_t)b & (SEEN_LINK_OBJECT_ALIGNMENT - 1)) == 0);
    CHECK(seen_link_live_count() == live_before + 2);
    CHECK(seen_link_reserved_bytes() > 0);
    memset(a, 0, sizeof(Node));
    memset(b, 0, sizeof(Node));

    int64_t la = seen_link_make(a);
    int64_t lb = seen_link_make(b);
    CHECK(la != SEEN_LINK_NULL && lb != SEEN_LINK_NULL && la != lb);
    CHECK((void*)(uintptr_t)((uint64_t)la & SEEN_LINK_ADDRESS_MASK) == (void*)a);
    CHECK((uint16_t)((uint64_t)la >> SEEN_LINK_GENERATION_SHIFT) == header_generation(a));
    CHECK(header_generation(a) >= SEEN_LINK_GENERATION_FIRST);
    CHECK(seen_link_make(NULL) == SEEN_LINK_NULL);

    // A doubly linked pair: the shape that needs links.
    a->next = lb;
    b->prev = la;
    a->value = 1;
    b->value = 2;
    CHECK(seen_link_check(la) == a);
    CHECK(inline_check(lb) == b);
    CHECK(((Node*)seen_link_check(((Node*)seen_link_check(la))->next))->value == 2);
    CHECK(((Node*)seen_link_check(b->prev))->value == 1);
    CHECK(seen_link_is_alive(la) == 1);
    CHECK(seen_link_get(lb) == b);

    // Owner index.
    CHECK(seen_link_owner_index(a) == -1);
    seen_link_set_owner_index(a, 41);
    CHECK(seen_link_owner_index(a) == 41);
    seen_link_set_owner_index(a, 0xFFFFFFFEll);
    CHECK(seen_link_owner_index(a) == 0xFFFFFFFEll);
    seen_link_set_owner_index(a, -1);
    CHECK(seen_link_owner_index(a) == -1);

    seen_link_free(a);
    seen_link_free(b);
    seen_link_free(NULL);
    CHECK(seen_link_live_count() == live_before);
}

static void test_stale_detection(void) {
    Node* first = (Node*)seen_link_alloc(sizeof(Node));
    int64_t stale = seen_link_make(first);
    seen_link_free(first);

    CHECK(seen_link_is_alive(stale) == 0);
    CHECK(seen_link_get(stale) == NULL);
    CHECK(PANICS_WITH("link.stale", seen_link_check(stale)));
    CHECK(strstr(panic_message, "dropped") != NULL);
    CHECK(PANICS_WITH("link.stale", inline_check(stale)));
    CHECK(PANICS_WITH("link.stale", seen_link_pin_shared(stale)));
    CHECK(PANICS_WITH("link.stale", seen_link_pin_exclusive(stale)));

    // The slot is recycled for the next object of the same class. The old
    // link names the same address and must still be rejected.
    Node* second = (Node*)seen_link_alloc(sizeof(Node));
    CHECK(second == first);
    int64_t fresh = seen_link_make(second);
    CHECK(fresh != stale);
    CHECK(seen_link_is_alive(fresh) == 1);
    CHECK(seen_link_is_alive(stale) == 0);
    CHECK(PANICS_WITH("link.stale", seen_link_check(stale)));
    CHECK(seen_link_check(fresh) == second);
    seen_link_free(second);

    // Null link.
    CHECK(seen_link_is_alive(SEEN_LINK_NULL) == 0);
    CHECK(seen_link_get(SEEN_LINK_NULL) == NULL);
    CHECK(PANICS_WITH("link.stale", seen_link_check(SEEN_LINK_NULL)));
    CHECK(strstr(panic_message, "null link") != NULL);
}

// Drive one slot through its whole generation space. Every link ever issued
// for the slot must stay dead, the slot must be retired rather than wrap,
// and the allocator must keep working with a different slot.
static void test_generation_retire(void) {
    enum { KEEP = 4096 };
    static int64_t kept[KEEP];
    int64_t retired_before = seen_link_retired_count();
    // An odd size class nobody else in this test uses, so the free list holds
    // exactly the one slot being cycled.
    const int64_t size = 200;
    void* slot = seen_link_alloc(size);
    void* original = slot;
    uint16_t generation = header_generation(slot);
    int64_t first_link = seen_link_make(slot);
    int64_t cycles = 0;
    int kept_count = 0;
    for (;;) {
        int64_t link = seen_link_make(slot);
        if ((cycles % 16) == 0 && kept_count < KEEP) kept[kept_count++] = link;
        seen_link_free(slot);
        cycles++;
        CHECK(seen_link_is_alive(link) == 0);
        if (seen_link_retired_count() != retired_before) break;
        slot = seen_link_alloc(size);
        CHECK(slot == original);
        uint16_t next = header_generation(slot);
        CHECK(next == (uint16_t)(generation + 1));   // never wraps, never repeats
        generation = next;
        CHECK(cycles < 70000);
    }
    CHECK(seen_link_retired_count() == retired_before + 1);
    CHECK(cycles == SEEN_LINK_GENERATION_LAST - SEEN_LINK_GENERATION_FIRST + 1);
    CHECK(header_generation(original) == SEEN_LINK_GENERATION_RETIRED);

    // The retired slot is never handed out again.
    void* replacement = seen_link_alloc(size);
    CHECK(replacement != original);
    CHECK(header_generation(replacement) == SEEN_LINK_GENERATION_FIRST);

    // No link ever issued for the retired slot can come back to life.
    CHECK(seen_link_is_alive(first_link) == 0);
    for (int i = 0; i < kept_count; i++) CHECK(seen_link_is_alive(kept[i]) == 0);
    CHECK(PANICS_WITH("link.stale", seen_link_check(first_link)));
    CHECK(strstr(panic_message, "slot retired") != NULL);
    // Every 16-bit generation paired with the retired address is dead,
    // including the retired marker itself, which no link may carry.
    for (uint64_t g = 0; g < 0xFFFF; g++) {
        CHECK(seen_link_is_alive((int64_t)((g << 48) | (uint64_t)(uintptr_t)original)) == 0);
    }
    seen_link_free(replacement);
}

static void test_pins(void) {
    Node* node = (Node*)seen_link_alloc(sizeof(Node));
    int64_t link = seen_link_make(node);

    // Shared pins nest.
    CHECK(seen_link_pin_shared(link) == node);
    CHECK(seen_link_pin_shared(link) == node);
    seen_link_object_pin_shared(node);
    // Exclusive conflicts with shared, through the link and the owner path.
    CHECK(PANICS_WITH("link.borrowed", seen_link_pin_exclusive(link)));
    CHECK(strstr(panic_message, "3 shared borrows") != NULL);
    CHECK(PANICS_WITH("link.borrowed", seen_link_object_pin_exclusive(node)));
    // Dropping a pinned object panics and leaves it alive.
    CHECK(PANICS_WITH("link.borrowed", seen_link_free(node)));
    CHECK(strstr(panic_message, "cannot drop") != NULL);
    CHECK(seen_link_is_alive(link) == 1);
    // Instant checks are still fine while pinned.
    CHECK(seen_link_check(link) == node);
    seen_link_release_shared(node);
    seen_link_release_shared(node);
    CHECK(PANICS_WITH("link.borrowed", seen_link_pin_exclusive(link)));
    seen_link_release_shared(node);

    // Exclusive excludes everything.
    CHECK(seen_link_pin_exclusive(link) == node);
    CHECK(PANICS_WITH("link.borrowed", seen_link_pin_shared(link)));
    CHECK(strstr(panic_message, "exclusive borrow") != NULL);
    CHECK(PANICS_WITH("link.borrowed", seen_link_pin_exclusive(link)));
    CHECK(PANICS_WITH("link.borrowed", seen_link_object_pin_shared(node)));
    CHECK(PANICS_WITH("link.borrowed", seen_link_free(node)));
    seen_link_release_exclusive(node);

    // After release both kinds work again.
    seen_link_object_pin_exclusive(node);
    seen_link_release_exclusive(node);
    CHECK(seen_link_pin_shared(link) == node);
    seen_link_release_shared(node);

    // Saturation: the 32768th shared pin panics instead of touching the
    // exclusive bit.
    for (unsigned i = 0; i < SEEN_LINK_PIN_SHARED_MAX; i++) seen_link_object_pin_shared(node);
    CHECK(PANICS_WITH("link.borrowed", seen_link_object_pin_shared(node)));
    CHECK(strstr(panic_message, "saturated") != NULL);
    for (unsigned i = 0; i < SEEN_LINK_PIN_SHARED_MAX; i++) seen_link_release_shared(node);

    seen_link_free(node);
    CHECK(seen_link_is_alive(link) == 0);
}

static void test_borrow_overlap(void) {
    seen_borrow_check_disjoint(1, 2);
    seen_borrow_check_disjoint(-1, 0);
    CHECK(PANICS_WITH("borrow.overlap", seen_borrow_check_disjoint(3, 3)));
    CHECK(strstr(panic_message, "index 3") != NULL);
}

static void test_size_classes(void) {
    static const int64_t sizes[] = {0, 1, 8, 16, 17, 24, 80, 81, 255, 1024, 1025,
                                    4096, 70000, 300000};
    enum { COUNT = sizeof(sizes) / sizeof(sizes[0]) };
    void* objects[COUNT];
    int64_t links[COUNT];
    for (int i = 0; i < COUNT; i++) {
        objects[i] = seen_link_alloc(sizes[i]);
        CHECK(((uintptr_t)objects[i] & (SEEN_LINK_OBJECT_ALIGNMENT - 1)) == 0);
        if (sizes[i] > 0) memset(objects[i], 0xA5, (size_t)sizes[i]);
        links[i] = seen_link_make(objects[i]);
    }
    for (int i = 0; i < COUNT; i++) {
        CHECK(seen_link_check(links[i]) == objects[i]);
        if (sizes[i] > 0) {
            CHECK(((unsigned char*)objects[i])[0] == 0xA5);
            CHECK(((unsigned char*)objects[i])[sizes[i] - 1] == 0xA5);
        }
    }
    for (int i = 0; i < COUNT; i++) {
        seen_link_free(objects[i]);
        CHECK(seen_link_is_alive(links[i]) == 0);
    }
    // Many objects of one class: distinct addresses, all checkable.
    enum { MANY = 20000 };
    static void* many[MANY];
    for (int i = 0; i < MANY; i++) {
        many[i] = seen_link_alloc(48);
        *(int64_t*)many[i] = i;
    }
    for (int i = 0; i < MANY; i++) {
        CHECK(*(int64_t*)seen_link_check(seen_link_make(many[i])) == i);
    }
    for (int i = 0; i < MANY; i++) seen_link_free(many[i]);

    // The header is the whole overhead: consecutive 16-byte objects are 24
    // bytes apart (the shuffled-walk cost the 16-byte prefix used to double).
    void* first = seen_link_alloc(16);
    void* second = seen_link_alloc(16);
    CHECK((char*)second - (char*)first == 24);
    seen_link_free(second);
    seen_link_free(first);

    // 16-byte alignment on request, for every size up to the dedicated range.
    for (int64_t size = 0; size <= 70000; size += (size < 2100 ? 1 : 997)) {
        void* a = seen_link_alloc_aligned(size, 16);
        void* b = seen_link_alloc_aligned(size, 16);
        CHECK(((uintptr_t)a & 15) == 0);
        CHECK(((uintptr_t)b & 15) == 0);
        if (size > 0) {
            memset(a, 0x5A, (size_t)size);
            memset(b, 0xC3, (size_t)size);
            CHECK(((unsigned char*)a)[size - 1] == 0x5A);
        }
        CHECK(seen_link_check(seen_link_make(a)) == a);
        seen_link_free(b);
        seen_link_free(a);
    }
    // Wider target layouts share size-class free lists with ordinary
    // objects. Both first allocation and recycled slots must stay aligned.
    int64_t live_before_wide = seen_link_live_count();
    for (int64_t alignment = 32; alignment <= 256; alignment *= 2) {
        for (int64_t size = 1; size <= 70000;
             size += (size < 1100 ? 13 : 997)) {
            void* a = seen_link_alloc_aligned(size, alignment);
            void* b = seen_link_alloc_aligned(size, alignment);
            CHECK(((uintptr_t)a & (uintptr_t)(alignment - 1)) == 0);
            CHECK(((uintptr_t)b & (uintptr_t)(alignment - 1)) == 0);
            memset(a, 0x5A, (size_t)size);
            memset(b, 0xC3, (size_t)size);
            CHECK(((unsigned char*)a)[size - 1] == 0x5A);
            int64_t old = seen_link_make(a);
            CHECK(seen_link_check(old) == a);
            seen_link_free(b);
            seen_link_free(a);
            CHECK(!seen_link_is_alive(old));
            void* reused = seen_link_alloc_aligned(size, alignment);
            CHECK(((uintptr_t)reused & (uintptr_t)(alignment - 1)) == 0);
            CHECK(!seen_link_is_alive(old));
            CHECK(seen_link_check(seen_link_make(reused)) == reused);
            seen_link_free(reused);
        }
    }
    CHECK(seen_link_live_count() == live_before_wide);
    void* small_aligned = seen_link_alloc_aligned(40, 8);
    CHECK(((uintptr_t)small_aligned & 7) == 0);
    seen_link_free(small_aligned);
}

// Drive `object` (which must be the only free slot of its class) through
// every remaining generation until it retires. Returns the links made on the
// way that the caller may keep.
static void exhaust_slot(void* object, int64_t size) {
    int64_t retired_before = seen_link_retired_count();
    void* slot = object;
    for (;;) {
        seen_link_free(slot);
        if (seen_link_retired_count() != retired_before) return;
        slot = seen_link_alloc(size);
        CHECK(slot == object);
    }
}

// Retired slots are reclaimed: once every slot overlapping a 4 KiB unit is
// retired the unit goes back to the OS (and the budget), reads zero, and
// links into it stay dead. A unit that still holds a live object is kept.
static void test_reclaim(void) {
    // Stride 1024 (payload 1016): slots start at segment+248+1024*i, so the
    // unit [4096, 8192) is overlapped by slots 3..7 and the unit
    // [8192, 12288) by slots 7..11. No other test uses this class.
    const int64_t size = 1016;
    enum { SLOTS = 12 };
    void* objects[SLOTS];
    for (int i = 0; i < SLOTS; i++) {
        objects[i] = seen_link_alloc(size);
        memset(objects[i], 0x11 * (i + 1), (size_t)size);
    }
    uintptr_t segment = (uintptr_t)objects[0] & ~(uintptr_t)((256u << 10) - 1);
    CHECK((uintptr_t)objects[0] - segment == 256);
    for (int i = 1; i < SLOTS; i++) CHECK((char*)objects[i] - (char*)objects[i - 1] == 1024);

    int64_t first_link = seen_link_make(objects[4]);
    int64_t reclaimed_before = seen_link_reclaimed_bytes();
    int64_t reserved_before = seen_link_reserved_bytes();
    for (int j = 3; j <= 7; j++) {
        CHECK(seen_link_reclaimed_bytes() == reclaimed_before);
        exhaust_slot(objects[j], size);
    }
    // Exactly the one unit whose slots are all retired was reclaimed.
    CHECK(seen_link_reclaimed_bytes() == reclaimed_before + 4096);
    CHECK(seen_link_reserved_bytes() == reserved_before - 4096);
    CHECK(header_generation(objects[4]) == SEEN_LINK_GENERATION_NONE);
    CHECK(header_generation(objects[3]) == SEEN_LINK_GENERATION_RETIRED);   // header in unit 0
    CHECK(seen_link_is_alive(first_link) == 0);
    CHECK(PANICS_WITH("link.stale", seen_link_check(first_link)));
    CHECK(strstr(panic_message, "reclaimed") != NULL);
    // Every generation a link can carry (1..0xFFFE; seen_link_make never
    // issues 0 or 0xFFFF) is dead against the reclaimed slot.
    for (uint64_t g = SEEN_LINK_GENERATION_FIRST; g <= SEEN_LINK_GENERATION_LAST; g++) {
        CHECK(seen_link_is_alive((int64_t)((g << 48) | (uint64_t)(uintptr_t)objects[5])) == 0);
    }
    // Neighbours are untouched; retired slots never come back.
    for (int i = 0; i < SLOTS; i++) {
        if (i >= 3 && i <= 7) continue;
        CHECK(((unsigned char*)objects[i])[size - 1] == (unsigned char)(0x11 * (i + 1)));
        CHECK(seen_link_check(seen_link_make(objects[i])) == objects[i]);
    }
    void* fresh = seen_link_alloc(size);
    for (int j = 3; j <= 7; j++) CHECK(fresh != objects[j]);
    seen_link_free(fresh);
    for (int i = 0; i < SLOTS; i++) {
        if (i < 3 || i > 7) seen_link_free(objects[i]);
    }
    // Live and free slots keep [8192, 12288) mapped and charged.
    CHECK(seen_link_reclaimed_bytes() == reclaimed_before + 4096);

    // A dedicated segment returns everything but its first unit.
    void* big = seen_link_alloc(100000);
    memset(big, 0x77, 100000);
    int64_t big_link = seen_link_make(big);
    reclaimed_before = seen_link_reclaimed_bytes();
    exhaust_slot(big, 100000);
    CHECK(seen_link_reclaimed_bytes() - reclaimed_before == 135168 - 4096);
    CHECK(header_generation(big) == SEEN_LINK_GENERATION_RETIRED);
    CHECK(seen_link_is_alive(big_link) == 0);
    void* big2 = seen_link_alloc(100000);
    CHECK(big2 != big);
    seen_link_free(big2);
}

// A thread allocates and frees link objects and exits. Its heap is parked
// and the next new thread adopts it, so slabs are reused and a link made in
// the dead thread stays detectably stale.
static int64_t thread_link;
static int64_t thread_reserved;

static void* thread_first(void* unused) {
    (void)unused;
    void* object = seen_link_alloc(120);
    thread_link = seen_link_make(object);
    for (int i = 0; i < 1000; i++) seen_link_free(seen_link_alloc(120));
    seen_link_free(object);
    thread_reserved = seen_link_reserved_bytes();
    return NULL;
}

static void* thread_second(void* unused) {
    (void)unused;
    void* object = seen_link_alloc(120);
    // Adopted the parked heap: no new slab was needed.
    int64_t adopted = seen_link_reserved_bytes() == thread_reserved;
    seen_link_free(object);
    return adopted ? (void*)1 : NULL;
}

static void test_thread_handover(void) {
    pthread_t thread;
    void* result = NULL;
    CHECK(pthread_create(&thread, NULL, thread_first, NULL) == 0);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(seen_link_is_alive(thread_link) == 0);
    CHECK(pthread_create(&thread, NULL, thread_second, NULL) == 0);
    CHECK(pthread_join(thread, &result) == 0);
    CHECK(result != NULL);
    CHECK(seen_link_is_alive(thread_link) == 0);
}

// ---------------------------------------------------------------------------
// Region routing core
// ---------------------------------------------------------------------------

static void test_region_scope(void) {
    CHECK(seen_region_scope_depth() == 0);
    CHECK(seen_region_route_target() == 0);
    int on_stack = 0;
    CHECK(seen_region_owns(&on_stack) == 0);
    void* heap = malloc(64);
    CHECK(seen_region_owns(heap) == 0);

    void* outer = seen_region_scope_enter(0, 0);
    CHECK(outer != NULL);
    CHECK(seen_region_scope_depth() == 1);
    CHECK(seen_region_route_target() == (int64_t)(intptr_t)outer);
    CHECK(seen_region_owns(heap) == 0);

    // Bump allocation, alignment, bulk growth past the first chunk.
    char* previous = NULL;
    int64_t total = 0;
    for (int i = 0; i < 20000; i++) {
        int64_t size = 1 + (i % 97);
        char* block = (char*)seen_region_scope_alloc(outer, size, 0);
        CHECK(((uintptr_t)block & 15) == 0);
        CHECK(block != previous);
        memset(block, (int)(i & 0xFF), (size_t)size);
        CHECK(seen_region_owns(block) == 1);
        CHECK(seen_region_owns(block + size - 1) == 1);
        previous = block;
        total += size;
    }
    CHECK(seen_region_scope_used(outer) == total);
    CHECK(seen_region_scope_reserved(outer) > 65536);   // grew by chunks
    void* wide = seen_region_scope_alloc(outer, 100, 4096);
    CHECK(((uintptr_t)wide & 4095) == 0);
    void* big = seen_region_scope_alloc(outer, 8 << 20, 64);   // larger than any chunk so far
    memset(big, 1, 8 << 20);
    CHECK(seen_region_owns(big) == 1);

    // Releasing a region-owned pointer is a no-op; a heap pointer is freed.
    seen_checked_free(big, 8 << 20);
    CHECK(((char*)big)[0] == 1);

    // Nested region, outside { }.
    void* inner = seen_region_scope_enter(1, 1);
    CHECK(seen_region_scope_depth() == 2);
    void* inner_block = seen_region_scope_alloc(inner, 32, 16);
    CHECK(seen_region_owns(inner_block) == 1);
    CHECK(seen_region_owns(big) == 1);
    int64_t token = seen_region_outside_begin();
    CHECK(token == (int64_t)(intptr_t)inner);
    CHECK(seen_region_route_target() == (int64_t)(intptr_t)outer);
    int64_t token2 = seen_region_outside_begin();
    CHECK(token2 == (int64_t)(intptr_t)outer);
    CHECK(seen_region_route_target() == 0);          // the heap
    int64_t token3 = seen_region_outside_begin();     // already outermost
    CHECK(token3 == 0 && seen_region_route_target() == 0);
    seen_region_outside_end(token3);
    seen_region_outside_end(token2);
    CHECK(seen_region_route_target() == (int64_t)(intptr_t)outer);
    seen_region_outside_end(token);
    CHECK(seen_region_route_target() == (int64_t)(intptr_t)inner);
    seen_region_scope_exit(inner);
    CHECK(seen_region_scope_depth() == 1);
    CHECK(seen_region_route_target() == (int64_t)(intptr_t)outer);
    CHECK(seen_region_owns(big) == 1);

    // A region entered inside `outside { }` restores the suspended target.
    token = seen_region_outside_begin();
    CHECK(seen_region_route_target() == 0);
    void* side = seen_region_scope_enter(4096, 0);
    CHECK(seen_region_route_target() == (int64_t)(intptr_t)side);
    seen_region_scope_exit(side);
    CHECK(seen_region_route_target() == 0);
    seen_region_outside_end(token);

    // Non-local exit: unwind several regions at once.
    int64_t mark = seen_region_scope_mark();
    int64_t target = seen_region_route_target();
    CHECK(mark == (int64_t)(intptr_t)outer);
    void* r1 = seen_region_scope_enter(0, 0);
    (void)seen_region_outside_begin();
    void* r2 = seen_region_scope_enter(0, 0);
    void* r3 = seen_region_scope_enter(0, 0);
    (void)seen_region_scope_alloc(r3, 100000, 16);
    (void)r1;
    (void)r2;
    CHECK(seen_region_scope_depth() == 4);
    seen_region_scope_unwind(mark, target);
    CHECK(seen_region_scope_depth() == 1);
    CHECK(seen_region_route_target() == (int64_t)(intptr_t)outer);

    seen_region_scope_exit(outer);
    CHECK(seen_region_scope_depth() == 0);
    CHECK(seen_region_route_target() == 0);
    CHECK(seen_region_owns(heap) == 0);
    seen_checked_free(heap, 64);

    // Deep nesting has no fixed limit.
    enum { DEPTH = 500 };
    static void* stack[DEPTH];
    for (int i = 0; i < DEPTH; i++) stack[i] = seen_region_scope_enter(1024, 0);
    CHECK(seen_region_scope_depth() == DEPTH);
    void* deep = seen_region_scope_alloc(stack[0], 16, 16);
    CHECK(seen_region_owns(deep) == 1);
    for (int i = DEPTH - 1; i >= 0; i--) seen_region_scope_exit(stack[i]);
    CHECK(seen_region_scope_depth() == 0);
}

// Routing state is per thread: a new thread starts unrouted and does not see
// the parent's region as its own.
static void* region_owned_by_main;

static void* thread_region(void* unused) {
    (void)unused;
    if (seen_region_scope_depth() != 0) return NULL;
    if (seen_region_route_target() != 0) return NULL;
    if (seen_region_owns(region_owned_by_main) != 0) return NULL;
    void* mine = seen_region_scope_enter(0, 0);
    void* block = seen_region_scope_alloc(mine, 64, 16);
    int owned = seen_region_owns(block) == 1;
    seen_region_scope_exit(mine);
    return owned ? (void*)1 : NULL;
}

static void test_region_threads(void) {
    void* region = seen_region_scope_enter(0, 0);
    region_owned_by_main = seen_region_scope_alloc(region, 64, 16);
    pthread_t thread;
    void* result = NULL;
    CHECK(pthread_create(&thread, NULL, thread_region, NULL) == 0);
    CHECK(pthread_join(thread, &result) == 0);
    CHECK(result != NULL);
    CHECK(seen_region_scope_depth() == 1);
    CHECK(seen_region_owns(region_owned_by_main) == 1);
    seen_region_scope_exit(region);
}

int main(void) {
    seen_link_set_panic_hook(capture_panic);
    test_abi_constants();
    test_allocation_and_links();
    test_stale_detection();
    test_generation_retire();
    test_pins();
    test_borrow_overlap();
    test_size_classes();
    test_reclaim();
    test_thread_handover();
    test_region_scope();
    test_region_threads();
    CHECK(seen_link_set_panic_hook(NULL) == capture_panic);
    printf("PASS: seen_link contract (%d checks)\n", checks_run);
    return 0;
}
