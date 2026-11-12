// Matrix Multiplication Benchmark (cache-blocked DGEMM)
// Port of the Seen reference benchmarks/production/01_matrix_mult.seen.
// Parameters: size = 1024, block_size = 64, LCG seeds 12345 / 67890,
// matrices are flat row-major std::vector<double>, indices are 64-bit.
// Single-shot protocol: one blocked multiply into a zeroed C, one
// `Checksum:` line (sum of all elements of C). No timing, no warmup.
// Differences from Seen: none.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

static std::vector<double> matrix_new(int64_t size) {
    return std::vector<double>(size * size, 0.0);
}

static void matrix_fill_random(std::vector<double>& data, int64_t seed) {
    int64_t current_seed = seed;
    const int64_t len = static_cast<int64_t>(data.size());
    for (int64_t i = 0; i < len; i++) {
        current_seed = (current_seed * 1103515245 + 12345) % 2147483647;
        if (current_seed < 0) {
            current_seed = -current_seed;
        }
        const int64_t value_int = current_seed % 10000;
        data[i] = static_cast<double>(value_int) / 10000.0;
    }
}

static void matrix_multiply(const std::vector<double>& a, const std::vector<double>& b,
                            std::vector<double>& c, int64_t size) {
    const int64_t block_size = 64;

    for (int64_t ii = 0; ii < size; ii += block_size) {
        for (int64_t jj = 0; jj < size; jj += block_size) {
            for (int64_t kk = 0; kk < size; kk += block_size) {
                const int64_t i_end = std::min(ii + block_size, size);
                const int64_t j_end = std::min(jj + block_size, size);
                const int64_t k_end = std::min(kk + block_size, size);

                for (int64_t i = ii; i < i_end; i++) {
                    for (int64_t j = jj; j < j_end; j++) {
                        double sum = c[i * size + j];
                        for (int64_t k = kk; k < k_end; k++) {
                            sum += a[i * size + k] * b[k * size + j];
                        }
                        c[i * size + j] = sum;
                    }
                }
            }
        }
    }
}

static double compute_checksum(const std::vector<double>& data) {
    double sum = 0.0;
    const int64_t len = static_cast<int64_t>(data.size());
    for (int64_t i = 0; i < len; i++) {
        sum += data[i];
    }
    return sum;
}

int main() {
    const int64_t size = 1024;
    std::vector<double> a = matrix_new(size);
    std::vector<double> b = matrix_new(size);
    std::vector<double> c = matrix_new(size);
    matrix_fill_random(a, 12345);
    matrix_fill_random(b, 67890);
    matrix_multiply(a, b, c, size);
    std::printf("Checksum: %.9f\n", compute_checksum(c));
    return 0;
}
