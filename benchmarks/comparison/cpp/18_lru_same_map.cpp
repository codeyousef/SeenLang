// Port of the Seen reference benchmarks/production/18_lru_same_map.seen.
// LRU Cache Benchmark, same hash map in every language (18).
// The LRU logic, parameters and checksum are those of 08_lru_cache. The only
// difference: instead of each language's standard hash map (08), every
// language runs the same hand-written open-addressing table, so this benchmark
// compares the languages on identical code rather than their libraries:
//   * 2^18 = 262,144 slots (keys and values in two Int arrays), EMPTY = -1,
//     never resized (at most 100,000 live keys, load factor <= 0.39);
//   * home slot = ((key * 2654435761) >> 12) & (2^18 - 1); keys are below
//     200,003, so the product stays below 2^50 (no overflow in any language);
//   * linear probing; removal by backward shift (no tombstones).
// C++: std::vector<int64_t> tables, operator[] (unchecked, as idiomatic C++).
// Single-shot protocol: one `Checksum:` line. Differences from Seen: head/tail
// are passed as int64_t& (Seen uses one-element arrays).
#include <cstdint>
#include <cstdio>
#include <vector>

static constexpr int64_t MASK = (int64_t(1) << 18) - 1;
static constexpr int64_t EMPTY = -1;

static int64_t map_home(int64_t key) { return ((key * 2654435761LL) >> 12) & MASK; }

static int64_t map_find(const std::vector<int64_t>& mkeys, int64_t key) {
    int64_t i = map_home(key);
    for (;;) {
        const int64_t k = mkeys[i];
        if (k == key) return i;
        if (k == EMPTY) return -1;
        i = (i + 1) & MASK;
    }
}

static int64_t map_get(const std::vector<int64_t>& mkeys, const std::vector<int64_t>& mvals, int64_t key) {
    const int64_t i = map_find(mkeys, key);
    if (i < 0) return -1;
    return mvals[i];
}

static void map_insert(std::vector<int64_t>& mkeys, std::vector<int64_t>& mvals, int64_t key, int64_t value) {
    int64_t i = map_home(key);
    for (;;) {
        const int64_t k = mkeys[i];
        if (k == EMPTY || k == key) {
            mkeys[i] = key;
            mvals[i] = value;
            return;
        }
        i = (i + 1) & MASK;
    }
}

// Backward-shift deletion: move later entries of the probe run into the
// hole unless their home slot lies cyclically in (hole, entry].
static void map_remove(std::vector<int64_t>& mkeys, std::vector<int64_t>& mvals, int64_t key) {
    int64_t i = map_find(mkeys, key);
    if (i < 0) return;
    for (;;) {
        int64_t j = i;
        for (;;) {
            j = (j + 1) & MASK;
            const int64_t kj = mkeys[j];
            if (kj == EMPTY) {
                mkeys[i] = EMPTY;
                return;
            }
            const int64_t h = map_home(kj);
            const bool stays = i <= j ? (i < h && h <= j) : (i < h || h <= j);
            if (!stays) break;
        }
        mkeys[i] = mkeys[j];
        mvals[i] = mvals[j];
        i = j;
    }
}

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
    std::vector<int64_t> mkeys(MASK + 1, EMPTY);
    std::vector<int64_t> mvals(MASK + 1, 0);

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
            const int64_t node_idx = map_get(mkeys, mvals, key);
            if (node_idx >= 0) {
                checksum += values[node_idx];
                move_to_front(node_idx, prev, next, head, tail);
            }
        } else {
            // PUT operation
            const int64_t exist_idx = map_get(mkeys, mvals, key);
            if (exist_idx >= 0) {
                // Update existing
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
                    map_remove(mkeys, mvals, old_key);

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
                map_insert(mkeys, mvals, key, node_idx);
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
