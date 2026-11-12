// LRU Cache Benchmark
// Port of the Seen reference benchmarks/production/08_lru_cache.seen.
// Parameters: 10,000,000 operations, capacity 100,000, 70% get / 30% put
// (by i % 10), keys from a 31-bit LCG (rng = (rng * 1103515245 + 12345)
// % 2^31, key = rng % 200003, seed 42), value = key * 2.
// Hash map: the C++ standard library std::unordered_map<int64_t, int64_t>
// (default std::hash) maps key -> node index and is pre-sized with
// reserve(capacity * 2), like Seen's HashMap<Int, Int>(capacity * 2).
// The doubly-linked list is the same parallel-array design as Seen
// (keys / values / prev / next / free list, all std::vector<int64_t>).
// Checksum = sum of the values returned by successful gets.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: Seen passes head/tail as one-element arrays because
// that is its way to pass an Int by reference; C++ passes int64_t&.
#include <cstdint>
#include <cstdio>
#include <unordered_map>
#include <vector>

static void move_to_front(int64_t node_idx, std::vector<int64_t>& prev, std::vector<int64_t>& next,
                          int64_t& head, int64_t& tail) {
    if (node_idx == head) {
        return;
    }
    // Unlink from current position
    const int64_t p = prev[node_idx];
    const int64_t nx = next[node_idx];
    if (p >= 0) {
        next[p] = nx;
    }
    if (nx >= 0) {
        prev[nx] = p;
    }
    if (node_idx == tail) {
        tail = p;
    }
    // Link at front
    prev[node_idx] = -1;
    next[node_idx] = head;
    const int64_t h = head;
    if (h >= 0) {
        prev[h] = node_idx;
    }
    head = node_idx;
}

static int64_t benchmark_lru(int64_t n, int64_t capacity) {
    std::unordered_map<int64_t, int64_t> map;
    map.reserve(static_cast<std::size_t>(capacity * 2));

    // Parallel arrays for the doubly-linked list nodes
    std::vector<int64_t> keys(capacity, 0);
    std::vector<int64_t> values(capacity, 0);
    std::vector<int64_t> prev(capacity, -1);
    std::vector<int64_t> next(capacity, -1);

    // Free list: initially all indices are free
    std::vector<int64_t> free_list(capacity, 0);
    int64_t free_count = capacity;
    for (int64_t fi = 0; fi < capacity; fi++) {
        free_list[fi] = fi;
    }

    int64_t head = -1;
    int64_t tail = -1;
    int64_t size = 0;
    int64_t checksum = 0;

    // LCG (31-bit state, never overflows 64 bits); keys fall in [0, key_space)
    // with key_space ~ 2x capacity so that gets hit and puts evict.
    const int64_t key_space = 200003;
    int64_t rng = 42;

    for (int64_t i = 0; i < n; i++) {
        rng = (rng * 1103515245 + 12345) % 2147483648LL;
        const int64_t key = rng % key_space;

        // 70% get, 30% put based on i % 10
        const int64_t rem2 = i - (i / 10) * 10;

        if (rem2 < 7) {
            // GET operation
            const auto it = map.find(key);
            if (it != map.end()) {
                const int64_t node_idx = it->second;
                checksum += values[node_idx];
                move_to_front(node_idx, prev, next, head, tail);
            }
        } else {
            // PUT operation
            const auto it = map.find(key);
            if (it != map.end()) {
                // Update existing
                const int64_t exist_idx = it->second;
                values[exist_idx] = key * 2;
                move_to_front(exist_idx, prev, next, head, tail);
            } else {
                // Insert new
                int64_t node_idx = -1;
                if (free_count > 0) {
                    free_count--;
                    node_idx = free_list[free_count];
                    size++;
                }
                if (node_idx < 0) {
                    // Evict LRU (tail)
                    node_idx = tail;
                    const int64_t old_key = keys[node_idx];
                    map.erase(old_key);

                    const int64_t p = prev[node_idx];
                    tail = p;
                    if (p >= 0) {
                        next[p] = -1;
                    } else {
                        head = -1;
                    }
                }

                keys[node_idx] = key;
                values[node_idx] = key * 2;
                prev[node_idx] = -1;
                const int64_t h = head;
                next[node_idx] = h;
                if (h >= 0) {
                    prev[h] = node_idx;
                }
                head = node_idx;
                if (tail < 0) {
                    tail = node_idx;
                }
                map.emplace(key, node_idx);
            }
        }
    }

    (void)size;
    return checksum;
}

int main() {
    const int64_t n = 10000000;
    const int64_t capacity = 100000;
    std::printf("Checksum: %lld\n", static_cast<long long>(benchmark_lru(n, capacity)));
    return 0;
}
