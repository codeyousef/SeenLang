// steady_state (C++) - does RSS stay flat in a long-running bounded cache?
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * a cache of at most CAP = 100,000 entries: hash map key -> small heap
//     object (3 x 64-bit fields), plus a ring buffer of keys for FIFO eviction;
//   * ROUNDS = 50 rounds of PER_ROUND = 200,000 steps (10,000,000 in total).
//     Each step: if the cache is full, evict the oldest key (remove from the
//     map, fold and free its object); insert a new unique key with a freshly
//     allocated object; look up one pseudo-random live key and fold its value;
//   * RSS is sampled after every round: rss_round_NN_kb is printed for rounds
//     1, 5, 10, ..., 50 and rss_steady_min_kb / rss_steady_max_kb cover rounds
//     26..50 (the second half);
//   * finally every entry is removed and freed and the map is destroyed
//     (rss_after_free_kb).
//
// C++ facilities used: std::unordered_map<int64_t, std::unique_ptr<Entry>>
// (reserve()), new/delete per entry (glibc malloc), std::vector<int64_t> ring.
// RSS is read from /proc/self/statm.

#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <unordered_map>
#include <vector>
#include <unistd.h>

struct Entry {
    int64_t key;
    int64_t x;
    int64_t y;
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
    const int64_t CAP = 100000;
    const int64_t ROUNDS = 50;
    const int64_t PER_ROUND = 200000;
    const int64_t MODULUS = 1000000007;

    prime_allocator();

    std::printf("Metric rss_before_kb: %lld\n", (long long)rss_kb());

    int64_t rng = 42;
    int64_t checksum = 0;
    {
        std::unordered_map<int64_t, std::unique_ptr<Entry>> map;
        map.reserve(CAP);
        std::vector<int64_t> ring(CAP, 0);
        int64_t head = 0;
        int64_t count = 0;
        int64_t g = 0;
        int64_t steady_min = 0;
        int64_t steady_max = 0;

        for (int64_t round = 1; round <= ROUNDS; round++) {
            for (int64_t s = 0; s < PER_ROUND; s++) {
                rng = (rng * 48271) % 2147483647;
                const int64_t key = (g * 2654435761LL) % 1099511627776LL + 1;
                if (count == CAP) {
                    auto it = map.find(ring[head]);
                    checksum = (checksum * 31 + it->second->x + it->second->y) % MODULUS;
                    map.erase(it);
                } else {
                    count++;
                }
                map.emplace(key, std::unique_ptr<Entry>(new Entry{key, rng % 1000003, g % 1000}));
                ring[head] = key;
                head++;
                if (head == CAP) head = 0;
                const int64_t probe = ring[rng % CAP];
                if (probe != 0) {
                    checksum = (checksum + map.find(probe)->second->x) % MODULUS;
                }
                g++;
            }
            const int64_t rss = rss_kb();
            if (round == 1 || round % 5 == 0) {
                std::printf("Metric rss_round_%02lld_kb: %lld\n", (long long)round, (long long)rss);
            }
            if (round > ROUNDS / 2) {
                if (steady_min == 0 || rss < steady_min) steady_min = rss;
                if (rss > steady_max) steady_max = rss;
            }
        }
        std::printf("Metric rss_steady_min_kb: %lld\n", (long long)steady_min);
        std::printf("Metric rss_steady_max_kb: %lld\n", (long long)steady_max);

        for (int64_t i = 0; i < CAP; i++) {
            const int64_t key = ring[i];
            if (key != 0) {
                auto it = map.find(key);
                checksum = (checksum * 31 + it->second->x + it->second->y) % MODULUS;
                map.erase(it);
            }
        }
    }
    std::printf("Metric rss_after_free_kb: %lld\n", (long long)rss_kb());
    std::printf("Checksum: %lld\n", (long long)checksum);
    return 0;
}
