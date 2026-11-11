// rss_return (C++) - is memory returned to the OS after a large structure is freed?
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * record RSS (rss_before_kb);
//   * allocate N = 4,000,000 small heap nodes (4 x 64-bit fields, 32 bytes each),
//     held in an array of pointers; record RSS (rss_peak_kb);
//   * fold a checksum over all nodes;
//   * free every node in index order, then the array; record RSS
//     (rss_after_free_kb). rss_retained_kb = rss_after_free_kb - rss_before_kb.
// No malloc_trim or allocator tuning is used: this is each language's default
// behaviour. RSS is read without allocating, so the measurement itself cannot
// change what the allocator does.
//
// C++ facilities used: std::unique_ptr<Node> per node (operator new/delete, i.e.
// glibc malloc), held in std::vector<std::unique_ptr<Node>> (reserve()).
// RSS is read from /proc/self/statm.

#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <vector>
#include <unistd.h>

struct Node {
    int64_t a;
    int64_t b;
    int64_t c;
    int64_t d;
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
    const int64_t N = 4000000;
    const int64_t MODULUS = 1000000007;

    prime_allocator();

    const int64_t before = rss_kb();
    std::printf("Metric rss_before_kb: %lld\n", (long long)before);

    int64_t rng = 42;
    int64_t checksum = 0;
    {
        std::vector<std::unique_ptr<Node>> nodes;
        nodes.reserve(N);
        for (int64_t i = 0; i < N; i++) {
            rng = (rng * 48271) % 2147483647;
            nodes.push_back(std::unique_ptr<Node>(new Node{i, rng, rng % 1000, i * 2}));
        }
        std::printf("Metric rss_peak_kb: %lld\n", (long long)rss_kb());

        for (const auto& node : nodes) {
            checksum = (checksum * 31 + node->a + node->b % 1000 + node->c + node->d) % MODULUS;
        }

        // Free every node in index order; the vector buffer goes at scope exit.
        for (int64_t i = 0; i < N; i++) nodes[i].reset();
    }
    const int64_t after = rss_kb();
    std::printf("Metric rss_after_free_kb: %lld\n", (long long)after);
    std::printf("Metric rss_retained_kb: %lld\n", (long long)(after - before));
    std::printf("Checksum: %lld\n", (long long)checksum);
    return 0;
}
