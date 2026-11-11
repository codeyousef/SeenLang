// Mandelbrot Set Benchmark
// Port of the Seen reference benchmarks/production/07_mandelbrot.seen.
// Parameters: 4096 x 4096 pixels (a power of two, so the pixel coordinates are exact and the
// checksum cannot depend on whether a compiler fuses multiply-add), max_iter = 100, bailout |z|^2 > 4.0,
// domain [-2.5, 1.0] x [-1.0, 1.0]. Iteration counts are accumulated
// directly into the checksum (no pixel array), counters are 64-bit.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cstdint>
#include <cstdio>

static int64_t mandelbrot_pixel(double cx, double cy, int64_t max_iter) {
    double zx = 0.0;
    double zy = 0.0;
    int64_t iteration = 0;

    while (iteration < max_iter) {
        const double zx2 = zx * zx;
        const double zy2 = zy * zy;

        if (zx2 + zy2 > 4.0) {
            return iteration;
        }

        const double new_zy = 2.0 * zx * zy + cy;
        zx = zx2 - zy2 + cx;
        zy = new_zy;

        iteration++;
    }

    return iteration;
}

static int64_t compute_mandelbrot(int64_t width, int64_t height, int64_t max_iter) {
    int64_t checksum = 0;

    const double x_min = -2.5;
    const double x_max = 1.0;
    const double y_min = -1.0;
    const double y_max = 1.0;

    const double x_scale = (x_max - x_min) / static_cast<double>(width);
    const double y_scale = (y_max - y_min) / static_cast<double>(height);

    for (int64_t y = 0; y < height; y++) {
        for (int64_t x = 0; x < width; x++) {
            const double cx = x_min + static_cast<double>(x) * x_scale;
            const double cy = y_min + static_cast<double>(y) * y_scale;

            const int64_t iter = mandelbrot_pixel(cx, cy, max_iter);
            checksum += iter;
        }
    }

    return checksum;
}

int main() {
    const int64_t width = 4096;
    const int64_t height = 4096;
    const int64_t max_iter = 100;
    std::printf("Checksum: %lld\n",
                static_cast<long long>(compute_mandelbrot(width, height, max_iter)));
    return 0;
}
