// arena (C++) - arena / region (bump) allocation with bulk reset.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * ROUNDS = 200 rounds; in each round allocate PER_ROUND = 250,000 nodes of
//     32 bytes (id, val, w: f64, prev pointer) from one arena, linking every
//     node to the previously allocated one;
//   * walk the list from the last node back to the first, folding the fields
//     into the checksum;
//   * reset the arena (bulk free) and start the next round.
// 50,000,000 arena allocations in total; 8 MB live per round.
//
// C++ facilities used: std::pmr::monotonic_buffer_resource over an 8 MiB
// caller-provided buffer (upstream: null_memory_resource, so nothing falls back
// to malloc), objects created with std::pmr::polymorphic_allocator<Node>, bulk
// reset with release().
// RSS is read from /proc/self/statm.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <memory_resource>
#include <unistd.h>

struct Node {
    int64_t id;
    int64_t val;
    double w;
    Node* prev;
};

// Resident set size in kB: second field of /proc/self/statm times 4 (4 kB
// pages). Uses open/read on a stack buffer (not stdio): no heap allocation,
// so measuring does not disturb the allocator state being measured.
static int64_t rss_kb() {
    char buf[256];
    const int fd = ::open("/proc/self/statm", O_RDONLY);
    if (fd < 0) return -1;
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    ssize_t i = 0;
    while (i < n && buf[i] != ' ') i++;
    i++;
    int64_t pages = 0;
    while (i < n && buf[i] >= '0' && buf[i] <= '9') {
        pages = pages * 10 + (buf[i] - '0');
        i++;
    }
    return pages * 4;
}

// Prime the allocator: allocate and free one small heap object before
// anything is measured. glibc 2.44 malloc does not trim the heap after a
// mass free when the process had never called free() before the structure
// was built; every real program has, so all four versions do this
// (README.md, "Allocator priming").
static void prime_allocator() {
    int64_t* p = new int64_t(0);
    __asm__ volatile("" : : "g"(p) : "memory");  // keep the pair from being elided
    delete p;
}

int main() {
    const int64_t ROUNDS = 200;
    const int64_t PER_ROUND = 250000;
    const std::size_t ARENA_BYTES = 8388608;
    const int64_t MODULUS = 1000000007;

    prime_allocator();

    std::printf("Metric rss_before_kb: %lld\n", (long long)rss_kb());

    int64_t rng = 42;
    int64_t checksum = 0;
    {
        std::unique_ptr<std::byte[]> buffer(new std::byte[ARENA_BYTES]);
        std::pmr::monotonic_buffer_resource arena(buffer.get(), ARENA_BYTES, std::pmr::null_memory_resource());
        std::pmr::polymorphic_allocator<Node> alloc(&arena);
        for (int64_t round = 0; round < ROUNDS; round++) {
            Node* prev = nullptr;
            for (int64_t k = 0; k < PER_ROUND; k++) {
                rng = (rng * 48271) % 2147483647;
                Node* node = alloc.allocate(1);
                ::new (node) Node{k, rng, (double)(rng % 1000) * 0.5, prev};
                prev = node;
            }
            for (Node* cur = prev; cur != nullptr; cur = cur->prev) {
                checksum = (checksum * 31 + cur->id + cur->val % 1000 + (int64_t)(cur->w * 2.0)) % MODULUS;
            }
            if (round == ROUNDS - 1) {
                std::printf("Metric rss_arena_kb: %lld\n", (long long)rss_kb());
            }
            arena.release();
        }
    }
    std::printf("Metric rss_after_free_kb: %lld\n", (long long)rss_kb());
    std::printf("Checksum: %lld\n", (long long)checksum);
    return 0;
}
