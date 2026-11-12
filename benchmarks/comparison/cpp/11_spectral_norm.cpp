// Spectral Norm Benchmark
// Port of the Seen reference benchmarks/production/11_spectral_norm.seen.
// Parameters: n = 5500, 10 power iterations (each = two A^T*A products).
// Vectors are std::vector<double>; eval_a does its index arithmetic in
// 64-bit integers (Seen's Int) before converting to double.
// Checksum = sqrt(u.v / v.v).
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

static double eval_a(int64_t i, int64_t j) {
    const int64_t ij = i + j;
    const int64_t denom = ij * (ij + 1) / 2 + i + 1;
    return 1.0 / static_cast<double>(denom);
}

static void multiply_av(const std::vector<double>& v, std::vector<double>& out, int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        double sum = 0.0;
        for (int64_t j = 0; j < n; j++) {
            sum += eval_a(i, j) * v[j];
        }
        out[i] = sum;
    }
}

static void multiply_atv(const std::vector<double>& v, std::vector<double>& out, int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        double sum = 0.0;
        for (int64_t j = 0; j < n; j++) {
            sum += eval_a(j, i) * v[j];
        }
        out[i] = sum;
    }
}

static void multiply_atav(const std::vector<double>& v, std::vector<double>& out,
                          std::vector<double>& tmp, int64_t n) {
    multiply_av(v, tmp, n);
    multiply_atv(tmp, out, n);
}

static double run_spectral_norm(int64_t n) {
    std::vector<double> u(n, 1.0);
    std::vector<double> v(n, 0.0);
    std::vector<double> tmp(n, 0.0);

    for (int64_t iter = 0; iter < 10; iter++) {
        multiply_atav(u, v, tmp, n);
        multiply_atav(v, u, tmp, n);
    }

    double vbv = 0.0;
    double vv = 0.0;
    for (int64_t i = 0; i < n; i++) {
        vbv += u[i] * v[i];
        vv += v[i] * v[i];
    }

    return std::sqrt(vbv / vv);
}

int main() {
    const int64_t n = 5500;
    std::printf("Checksum: %.9f\n", run_spectral_norm(n));
    return 0;
}
