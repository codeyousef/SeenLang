// Reverse Complement Benchmark
// Port of the Seen reference benchmarks/production/06_revcomp.seen.
// Parameters: n = 5,000,000 bases (LCG seed 42), 50 ping-pong repetitions.
// Sequences and the 256-entry complement table are 64-bit integers
// (std::vector<int64_t>, matching Seen's Array<Int>). Each repetition
// allocates a fresh result array and frees the previous sequence.
// checksum += next[r] * (r + 1) + next[n - 1 - r] per repetition, plus the
// sum of the final sequence.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: Seen's Array<Int>.withLength(len) becomes
// std::vector<int64_t>(len), which value-initializes (zero-fills) its
// elements; that is the ordinary C++ way to get a vector of a given length.
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

static std::vector<int64_t> create_complement_table() {
    std::vector<int64_t> table(256, 0);
    for (int64_t i = 0; i < 256; i++) {
        table[i] = i;
    }

    table[65] = 84;
    table[67] = 71;
    table[71] = 67;
    table[84] = 65;
    table[85] = 65;
    table[77] = 75;
    table[82] = 89;
    table[87] = 87;
    table[83] = 83;
    table[89] = 82;
    table[75] = 77;
    table[86] = 66;
    table[72] = 68;
    table[68] = 72;
    table[66] = 86;
    table[78] = 78;

    table[97] = 116;
    table[99] = 103;
    table[103] = 99;
    table[116] = 97;
    table[117] = 97;
    table[109] = 107;
    table[114] = 121;
    table[119] = 119;
    table[115] = 115;
    table[121] = 114;
    table[107] = 109;
    table[118] = 98;
    table[104] = 100;
    table[100] = 104;
    table[98] = 118;
    table[110] = 110;

    return table;
}

static std::vector<int64_t> reverse_complement(const std::vector<int64_t>& seq,
                                               const std::vector<int64_t>& table) {
    const int64_t len = static_cast<int64_t>(seq.size());
    std::vector<int64_t> result(len);

    for (int64_t i = 0; i < len; i++) {
        result[i] = table[seq[len - 1 - i]];
    }

    return result;
}

static std::vector<int64_t> generate_sequence(int64_t n, int64_t seed) {
    std::vector<int64_t> seq(n);
    std::vector<int64_t> bases(4, 0);
    bases[0] = 65;
    bases[1] = 67;
    bases[2] = 71;
    bases[3] = 84;

    int64_t current_seed = seed;
    for (int64_t i = 0; i < n; i++) {
        current_seed = (current_seed * 1103515245 + 12345) % 2147483647;
        if (current_seed < 0) {
            current_seed = -current_seed;
        }
        const int64_t idx = current_seed % 4;
        seq[i] = bases[idx];
    }

    return seq;
}

static int64_t compute_checksum(const std::vector<int64_t>& seq) {
    int64_t sum = 0;
    const int64_t len = static_cast<int64_t>(seq.size());
    for (int64_t i = 0; i < len; i++) {
        sum += seq[i];
    }
    return sum;
}

int main() {
    const int64_t n = 5000000;
    const int64_t reps = 50;
    const std::vector<int64_t> table = create_complement_table();
    std::vector<int64_t> cur = generate_sequence(n, 42);
    int64_t checksum = 0;
    for (int64_t r = 0; r < reps; r++) {
        std::vector<int64_t> next = reverse_complement(cur, table);
        checksum += next[r] * (r + 1) + next[n - 1 - r];
        cur = std::move(next);  // frees the previous sequence
    }
    checksum += compute_checksum(cur);
    std::printf("Checksum: %lld\n", static_cast<long long>(checksum));
    return 0;
}
