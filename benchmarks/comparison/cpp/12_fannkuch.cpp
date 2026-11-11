// Fannkuch-Redux Benchmark
// Port of the Seen reference benchmarks/production/12_fannkuch.seen.
// Parameters: N = 11. The perm / perm1 / count arrays hold 64-bit integers
// (std::vector<int64_t>, matching Seen's Array<Int>); all counters are
// 64-bit. Prints `Max flips: N`, then
// `Checksum: <alternating flip sum * 1000 + max_flips>`.
// Single-shot protocol: no timing, no warmup.
// Differences from Seen: Seen returns the two results through a two-element
// out array; C++ returns a small struct.
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

struct FannkuchResult {
    int64_t checksum;
    int64_t max_flips;
};

static FannkuchResult run_fannkuch(int64_t n) {
    std::vector<int64_t> perm(n, 0);
    std::vector<int64_t> perm1(n, 0);
    std::vector<int64_t> count(n, 0);

    for (int64_t idx = 0; idx < n; idx++) {
        perm1[idx] = idx;
    }

    int64_t max_flips = 0;
    int64_t checksum = 0;
    int64_t perm_count = 0;
    int64_t r = n;

    for (;;) {
        // Decrement r, setting count[r-1] = r
        while (r != 1) {
            count[r - 1] = r;
            r--;
        }

        // Copy perm1 to perm
        for (int64_t ci = 0; ci < n; ci++) {
            perm[ci] = perm1[ci];
        }

        // Count flips
        int64_t flips = 0;
        int64_t k = perm[0];
        while (k != 0) {
            // Reverse perm[0..k]
            int64_t lo = 0;
            int64_t hi = k;
            while (lo < hi) {
                std::swap(perm[lo], perm[hi]);
                lo++;
                hi--;
            }
            flips++;
            k = perm[0];
        }

        if (flips > max_flips) {
            max_flips = flips;
        }

        if (perm_count % 2 == 0) {
            checksum += flips;
        } else {
            checksum -= flips;
        }

        perm_count++;

        // Generate next permutation
        r = 1;
        for (;;) {
            if (r >= n) {
                // All permutations done
                return FannkuchResult{checksum, max_flips};
            }

            const int64_t perm0 = perm1[0];
            for (int64_t pi = 0; pi < r; pi++) {
                perm1[pi] = perm1[pi + 1];
            }
            perm1[r] = perm0;

            count[r] = count[r] - 1;
            if (count[r] > 0) {
                break;
            }
            r++;
        }
    }
}

int main() {
    const int64_t n = 11;
    const FannkuchResult result = run_fannkuch(n);
    std::printf("Max flips: %lld\n", static_cast<long long>(result.max_flips));
    std::printf("Checksum: %lld\n",
                static_cast<long long>(result.checksum * 1000 + result.max_flips));
    return 0;
}
