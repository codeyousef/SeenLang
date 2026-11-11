// Great-Circle Distance (Haversine) Benchmark
// Port of the Seen reference benchmarks/production/13_great_circle.seen.
// Parameters: n = 20,000,000 coordinate pairs from a golden-ratio spiral,
// earth radius 6371.0. Uses sin, cos, asin, sqrt from <cmath>.
// Checksum = sum of all distances.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cmath>
#include <cstdint>
#include <cstdio>

static double haversine(double lat1, double lon1, double lat2, double lon2) {
    const double earth_radius = 6371.0;
    const double half_dlat = (lat2 - lat1) / 2.0;
    const double half_dlon = (lon2 - lon1) / 2.0;
    const double a = std::sin(half_dlat) * std::sin(half_dlat) +
                     std::cos(lat1) * std::cos(lat2) * std::sin(half_dlon) * std::sin(half_dlon);
    return earth_radius * 2.0 * std::asin(std::sqrt(a));
}

static double run_great_circle(int64_t n) {
    const double pi = 3.141592653589793;
    const double golden_ratio = 1.618033988749895;
    double total_distance = 0.0;

    // Generate pairs using golden ratio spiral on sphere
    for (int64_t i = 0; i < n; i++) {
        // Point 1 from golden spiral
        const double t1 = static_cast<double>(i) / static_cast<double>(n);
        const double lat1 = std::asin(2.0 * t1 - 1.0);
        const double lon1 = 2.0 * pi * golden_ratio * static_cast<double>(i);

        // Point 2 from offset golden spiral
        const int64_t j = i + 1;
        const double t2 = static_cast<double>(j) / static_cast<double>(n);
        const double lat2 = std::asin(2.0 * t2 - 1.0);
        const double lon2 = 2.0 * pi * golden_ratio * static_cast<double>(j);

        const double dist = haversine(lat1, lon1, lat2, lon2);
        total_distance += dist;
    }

    return total_distance;
}

int main() {
    const int64_t n = 20000000;
    std::printf("Checksum: %.9f\n", run_great_circle(n));
    return 0;
}
