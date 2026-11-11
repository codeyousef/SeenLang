// Euler Totient (Number Theory) Benchmark
// Port of the Seen reference benchmarks/production/16_euler_totient.seen.
// Parameters: sum of phi(n) for n = 1..10000, phi computed by brute force
// (count k in [1, n) with gcd(k, n) == 1) using a hand-written Euclidean
// GCD on 64-bit signed integers.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cstdint>
#include <cstdio>

static int64_t seen_gcd(int64_t a, int64_t b) {
    int64_t x = a;
    int64_t y = b;
    while (y > 0) {
        const int64_t temp = y;
        y = x % y;
        x = temp;
    }
    return x;
}

static int64_t euler_totient(int64_t n) {
    int64_t count = 0;
    for (int64_t k = 1; k < n; k++) {
        if (seen_gcd(k, n) == 1) {
            count++;
        }
    }
    return count;
}

static int64_t run_totient_sum(int64_t limit) {
    int64_t total = 0;
    for (int64_t n = 1; n <= limit; n++) {
        total += euler_totient(n);
    }
    return total;
}

int main() {
    const int64_t n = 10000;
    std::printf("Checksum: %lld\n", static_cast<long long>(run_totient_sum(n)));
    return 0;
}
