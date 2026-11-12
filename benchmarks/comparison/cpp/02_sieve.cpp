// Sieve of Eratosthenes Benchmark
// Port of the Seen reference benchmarks/production/02_sieve.seen.
// Parameters: limit = 10,000,000, 10 repetitions. Flags are 64-bit integers
// (std::vector<int64_t>, matching Seen's Array<Int>); primes are pushed to a
// growable std::vector<int64_t> that starts empty. Both arrays are allocated
// and freed in every repetition. checksum += prime count + prime sum per rep.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cstdint>
#include <cstdio>
#include <vector>

static std::vector<int64_t> sieve_of_eratosthenes(int64_t limit) {
    std::vector<int64_t> is_prime(limit + 1, 1);

    is_prime[0] = 0;
    is_prime[1] = 0;

    for (int64_t p = 2; p * p <= limit; p++) {
        if (is_prime[p] != 0) {
            for (int64_t j = p * p; j <= limit; j += p) {
                is_prime[j] = 0;
            }
        }
    }

    std::vector<int64_t> primes;
    for (int64_t idx = 2; idx <= limit; idx++) {
        if (is_prime[idx] != 0) {
            primes.push_back(idx);
        }
    }

    return primes;  // is_prime is freed here
}

static int64_t compute_checksum(const std::vector<int64_t>& primes) {
    int64_t sum = 0;
    const int64_t len = static_cast<int64_t>(primes.size());
    for (int64_t i = 0; i < len; i++) {
        sum += primes[i];
    }
    return sum;
}

int main() {
    const int64_t limit = 10000000;
    const int64_t reps = 10;
    int64_t checksum = 0;
    for (int64_t r = 0; r < reps; r++) {
        std::vector<int64_t> primes = sieve_of_eratosthenes(limit);
        checksum += static_cast<int64_t>(primes.size()) + compute_checksum(primes);
        // primes is freed at the end of each repetition
    }
    std::printf("Checksum: %lld\n", static_cast<long long>(checksum));
    return 0;
}
