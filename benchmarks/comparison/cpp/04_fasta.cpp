// FASTA Generation Benchmark
// Port of the Seen reference benchmarks/production/04_fasta.seen.
// Parameters: n = 5,000,000; repeat_fasta(alu, 2n), random_fasta(IUB, 3n),
// random_fasta(HomoSapiens, 5n) sharing one LCG (seed 42,
// seed = (seed * 3877 + 29573) % 139968). Sequences and frequency symbols
// are 64-bit integers (std::vector<int64_t>, matching Seen's Array<Int>);
// all three sequences stay alive until the checksum (sum of all elements).
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct Random {
    int64_t seed;

    explicit Random(int64_t s) : seed(s) {}

    double next() {
        seed = (seed * 3877 + 29573) % 139968;
        return static_cast<double>(seed) / 139968.0;
    }
};

static void make_cumulative(std::vector<double>& freq_probs, int64_t count) {
    double cumulative = 0.0;
    for (int64_t i = 0; i < count; i++) {
        cumulative += freq_probs[i];
        freq_probs[i] = cumulative;
    }
}

static std::vector<int64_t> repeat_fasta(const std::vector<int64_t>& s, int64_t n) {
    std::vector<int64_t> result(n, 0);
    const int64_t len = static_cast<int64_t>(s.size());
    for (int64_t i = 0; i < n; i++) {
        result[i] = s[i % len];
    }
    return result;
}

static std::vector<int64_t> random_fasta(const std::vector<int64_t>& freq_chars,
                                         const std::vector<double>& freq_probs,
                                         int64_t num_freqs, int64_t n, Random& rng) {
    std::vector<int64_t> result(n, 0);
    for (int64_t i = 0; i < n; i++) {
        const double r = rng.next();
        // Early-break search: stop scanning as soon as we find the match
        int64_t si = 0;
        while (si < num_freqs) {
            if (r < freq_probs[si]) {
                result[i] = freq_chars[si];
                break;
            }
            si++;
        }
        if (si == num_freqs) {
            result[i] = freq_chars[num_freqs - 1];
        }
    }
    return result;
}

static int64_t compute_checksum(const std::vector<int64_t>& data) {
    int64_t sum = 0;
    const int64_t len = static_cast<int64_t>(data.size());
    for (int64_t i = 0; i < len; i++) {
        sum += data[i];
    }
    return sum;
}

int main() {
    const int64_t n = 5000000;

    std::vector<int64_t> alu;
    const std::string alu_str =
        "GGCCGGGCGCGGTGGCTCACGCCTGTAATCCCAGCACTTTGGGAGGCCGAGGCGGGCGGATCACCTGAGGTCAGGAGTTCGAGACCAGCCTGGCCAACATGGTGAAACCCCGTCTCTACTAAAAATACAAAAATTAGCCGGGCGTGGTGGCGCGCGCCTGTAATCCCAGCTACTCGGGAGGCTGAGGCAGGAGAATCGCTTGAACCCGGGAGGCGGAGGTTGCAGTGAGCCGAGATCGCGCCACTGCACTCCAGCCTGGGCGACAGAGCGAGACTCCGTCTCAAAAA";
    for (int64_t ai = 0; ai < 287; ai++) {
        alu.push_back(static_cast<unsigned char>(alu_str[ai]));
    }

    // Homo sapiens frequency table (4 entries)
    std::vector<int64_t> hs_chars = {97, 99, 103, 116};
    std::vector<double> hs_probs = {0.3029549426680, 0.1979883004921, 0.1975473066391,
                                    0.3015094502008};
    make_cumulative(hs_probs, 4);

    // IUB frequency table (15 entries)
    std::vector<int64_t> iub_chars = {97, 99, 103, 116, 66, 68, 72, 75, 77, 78, 82, 83, 86, 87, 89};
    std::vector<double> iub_probs = {0.27, 0.12, 0.12, 0.27, 0.02, 0.02, 0.02, 0.02,
                                     0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02};
    make_cumulative(iub_probs, 15);

    Random rng(42);
    const std::vector<int64_t> seq1 = repeat_fasta(alu, n * 2);
    const std::vector<int64_t> seq2 = random_fasta(iub_chars, iub_probs, 15, n * 3, rng);
    const std::vector<int64_t> seq3 = random_fasta(hs_chars, hs_probs, 4, n * 5, rng);
    const int64_t checksum = compute_checksum(seq1) + compute_checksum(seq2) + compute_checksum(seq3);
    std::printf("Checksum: %lld\n", static_cast<long long>(checksum));
    return 0;
}
