// footprint (C++) - resident memory of three common data structures.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions); each phase
// builds the structure, reports RSS, folds a checksum over it, frees it and
// reports RSS again before the next phase starts:
//   1. 10,000,000 records { int64, int64, double } in an array;
//   2. a 1,000,000-entry hash map int64 -> int64;
//   3. 1,000,000 short strings "item-<i>" (6-11 bytes) in an array.
// "*_delta_kb" is RSS after building minus RSS just before that phase.
// An optional argument (structs | hashmap | strings) runs a single phase in a
// fresh process, so that memory retained from an earlier phase cannot be
// reused by (and hide the cost of) a later one. Default: all three, in order.
//
// C++ facilities used:
//   1. std::vector<Rec> (contiguous, 24 bytes/record), reserve();
//   2. std::unordered_map<int64_t, int64_t> (node-based, std::hash), reserve();
//   3. std::vector<std::string>, each built with "item-" + std::to_string(i).
//      Note: all of these strings fit libstdc++'s 15-byte small-string buffer,
//      so they need no heap allocation beyond the 32-byte std::string itself.
// Everything is released by destructors (scope exit). RSS is read from
// /proc/self/statm.

#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <unistd.h>

struct Rec {
    int64_t a;
    int64_t b;
    double c;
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

static int64_t structs_phase(int64_t n, int64_t modulus) {
    const int64_t base = rss_kb();
    int64_t sum = 0;
    {
        std::vector<Rec> recs;
        recs.reserve(n);
        for (int64_t i = 0; i < n; i++) {
            recs.push_back(Rec{i, i * 3, (double)(i % 1000) * 0.25});
        }
        const int64_t built = rss_kb();
        std::printf("Metric rss_structs_kb: %lld\n", (long long)built);
        std::printf("Metric rss_structs_delta_kb: %lld\n", (long long)(built - base));
        for (const Rec& rec : recs) {
            sum = (sum + rec.a + rec.b + (int64_t)(rec.c * 4.0)) % modulus;
        }
    }
    std::printf("Metric rss_after_structs_free_kb: %lld\n", (long long)rss_kb());
    return sum;
}

static int64_t hashmap_phase(int64_t n, int64_t modulus) {
    const int64_t base = rss_kb();
    int64_t sum = 0;
    {
        std::unordered_map<int64_t, int64_t> map;
        map.reserve(n);
        for (int64_t i = 0; i < n; i++) {
            map[(i * 2654435761LL) % 1099511627776LL] = i;
        }
        const int64_t built = rss_kb();
        std::printf("Metric rss_hashmap_kb: %lld\n", (long long)built);
        std::printf("Metric rss_hashmap_delta_kb: %lld\n", (long long)(built - base));
        for (int64_t i = 0; i < n; i++) {
            auto it = map.find((i * 2654435761LL) % 1099511627776LL);
            const int64_t v = it == map.end() ? -1 : it->second;
            sum = (sum * 31 + v) % modulus;
        }
    }
    std::printf("Metric rss_after_hashmap_free_kb: %lld\n", (long long)rss_kb());
    return sum;
}

static int64_t strings_phase(int64_t n, int64_t modulus) {
    const int64_t base = rss_kb();
    int64_t sum = 0;
    {
        std::vector<std::string> strs;
        strs.reserve(n);
        for (int64_t i = 0; i < n; i++) {
            strs.push_back("item-" + std::to_string(i));
        }
        const int64_t built = rss_kb();
        std::printf("Metric rss_strings_kb: %lld\n", (long long)built);
        std::printf("Metric rss_strings_delta_kb: %lld\n", (long long)(built - base));
        for (const std::string& s : strs) {
            sum = (sum * 31 + (int64_t)s.size() + (int64_t)(unsigned char)s[s.size() - 1]) % modulus;
        }
    }
    std::printf("Metric rss_after_strings_free_kb: %lld\n", (long long)rss_kb());
    return sum;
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

int main(int argc, char** argv) {
    const int64_t MODULUS = 1000000007;
    // Optional argument: structs | hashmap | strings (default: all three).
    const std::string phase = argc > 1 ? argv[1] : "all";

    prime_allocator();

    std::printf("Metric rss_baseline_kb: %lld\n", (long long)rss_kb());
    int64_t c1 = 0, c2 = 0, c3 = 0;
    if (phase == "all" || phase == "structs") c1 = structs_phase(10000000, MODULUS);
    if (phase == "all" || phase == "hashmap") c2 = hashmap_phase(1000000, MODULUS);
    if (phase == "all" || phase == "strings") c3 = strings_phase(1000000, MODULUS);
    const int64_t checksum = ((c1 * 31 + c2) % MODULUS * 31 + c3) % MODULUS;
    std::printf("Checksum: %lld\n", (long long)checksum);
    return 0;
}
