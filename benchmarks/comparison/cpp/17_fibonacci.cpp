// Fibonacci Benchmark
// Port of the Seen reference benchmarks/production/17_fibonacci.seen.
// Parameters: n = 4,000,000,000; iterative sum of the first n Fibonacci
// numbers. The sum (and the Fibonacci terms) wrap modulo 2^64.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: Seen's Int wraps on overflow (two's complement),
// but signed overflow is undefined behaviour in C++, so the arithmetic is
// done in uint64_t (which wraps by definition) and the result is converted
// to int64_t for printing. The machine operations are identical.
#include <cstdint>
#include <cstdio>

static int64_t benchmark_fib(int64_t n) {
    uint64_t a = 0;
    uint64_t b = 1;
    uint64_t sum = 0;
    for (int64_t i = 0; i < n; i++) {
        sum += a;
        const uint64_t c = a + b;
        a = b;
        b = c;
    }
    return static_cast<int64_t>(sum);
}

int main() {
    const int64_t n = 4000000000LL;
    std::printf("Checksum: %lld\n", static_cast<long long>(benchmark_fib(n)));
    return 0;
}
