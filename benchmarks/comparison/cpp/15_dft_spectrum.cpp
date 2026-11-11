// Discrete Fourier Transform (Power Spectrum) Benchmark
// Port of the Seen reference benchmarks/production/15_dft_spectrum.seen.
// Parameters: n = 8192 samples of a 3-sine signal (50, 120, 300 Hz), naive
// O(N^2) DFT over the first n/2 bins (one cos and one sin per inner step).
// Checksum (well conditioned): for every bin, log10(power + 1) + sqrt(power),
// plus atan2(im, re) only for bins with power > 1.0.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

static double run_dft(int64_t n) {
    const double two_pi = 6.283185307179586;

    // Generate synthetic signal: sum of 3 sine waves
    std::vector<double> signal(n, 0.0);
    for (int64_t i = 0; i < n; i++) {
        const double t = static_cast<double>(i) / static_cast<double>(n);
        // Frequencies: 50 Hz, 120 Hz, 300 Hz (sampled at n Hz)
        signal[i] = 1.0 * std::sin(two_pi * 50.0 * t) + 0.5 * std::sin(two_pi * 120.0 * t) +
                    0.3 * std::sin(two_pi * 300.0 * t);
    }

    // Compute DFT: X[k] = sum_{n=0}^{N-1} x[n] * exp(-j*2pi*k*n/N)
    // Real part: sum x[n] * cos(2pi*k*n/N)
    // Imag part: -sum x[n] * sin(2pi*k*n/N)
    const int64_t half_n = n / 2;
    std::vector<double> dft_re(half_n, 0.0);
    std::vector<double> dft_im(half_n, 0.0);

    for (int64_t k = 0; k < half_n; k++) {
        double re_sum = 0.0;
        double im_sum = 0.0;
        for (int64_t j = 0; j < n; j++) {
            const double angle = two_pi * static_cast<double>(k) * static_cast<double>(j) /
                                 static_cast<double>(n);
            re_sum += signal[j] * std::cos(angle);
            im_sum -= signal[j] * std::sin(angle);
        }
        dft_re[k] = re_sum;
        dft_im[k] = im_sum;
    }

    // Power spectrum. The checksum is numerically well conditioned: log10 and
    // sqrt of every bin, and the phase only for bins that carry real signal
    // (phase of a rounding-noise bin is arbitrary and would differ by platform).
    double checksum = 0.0;
    for (int64_t m = 0; m < half_n; m++) {
        const double power = dft_re[m] * dft_re[m] + dft_im[m] * dft_im[m];
        checksum += std::log10(power + 1.0) + std::sqrt(power);
        if (power > 1.0) {
            checksum += std::atan2(dft_im[m], dft_re[m]);
        }
    }
    return checksum;
}

int main() {
    const int64_t n = 8192;
    std::printf("Checksum: %.9f\n", run_dft(n));
    return 0;
}
