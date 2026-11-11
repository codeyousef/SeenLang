// alloc_churn (C++) - allocation churn of many small heap objects.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * a table of SLOTS = 100,000 live heap objects (4 fields, 32 bytes);
//   * STEPS = 20,000,000 times: pick a pseudo-random slot (MINSTD LCG), fold
//     the old object's fields into the checksum, free it, allocate a
//     replacement;
//   * finally fold and free every live object.
//
// C++ facilities used: std::unique_ptr<Node> per object (operator new/delete,
// i.e. glibc malloc), table is std::vector<std::unique_ptr<Node>>.
// RSS is read from /proc/self/statm.

#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <vector>
#include <unistd.h>

struct Node {
    int64_t id;
    int64_t a;
    int64_t b;
    double w;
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
    const int64_t SLOTS = 100000;
    const int64_t STEPS = 20000000;
    const int64_t MODULUS = 1000000007;

    prime_allocator();

    std::printf("Metric rss_before_kb: %lld\n", (long long)rss_kb());

    int64_t rng = 42;
    int64_t checksum = 0;
    std::vector<std::unique_ptr<Node>> table;
    table.reserve(SLOTS);
    for (int64_t i = 0; i < SLOTS; i++) {
        rng = (rng * 48271) % 2147483647;
        table.push_back(std::unique_ptr<Node>(new Node{i, rng, 0, (double)(rng % 1000) * 0.5}));
    }
    std::printf("Metric rss_live_kb: %lld\n", (long long)rss_kb());

    for (int64_t step = 0; step < STEPS; step++) {
        rng = (rng * 48271) % 2147483647;
        const int64_t slot = rng % SLOTS;
        Node* old = table[slot].get();
        checksum = (checksum * 31 + old->id + old->a % 1000 + old->b + (int64_t)(old->w * 2.0)) % MODULUS;
        const int64_t nb = old->b + 1;
        table[slot].reset();
        table[slot].reset(new Node{step, rng, nb, (double)(rng % 1000) * 0.5});
    }
    std::printf("Metric rss_end_kb: %lld\n", (long long)rss_kb());

    for (int64_t i = 0; i < SLOTS; i++) {
        checksum = (checksum * 31 + table[i]->id + table[i]->b) % MODULUS;
        table[i].reset();
    }
    std::vector<std::unique_ptr<Node>>().swap(table);
    std::printf("Metric rss_after_free_kb: %lld\n", (long long)rss_kb());
    std::printf("Checksum: %lld\n", (long long)checksum);
    return 0;
}
