// Great-Circle Distance (Haversine) Benchmark -- Zig port of the Seen
// reference benchmarks/production/13_great_circle.seen.
//
// Parameters: n = 20,000,000 coordinate pairs generated on a golden-ratio
// spiral, earth radius 6371.0. Checksum = sum of all distances.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: sin/cos/sqrt are Zig builtins (@sin, @cos, @sqrt;
// with -lc these resolve to the libc math library, as Seen's LLVM intrinsics
// do) and asin is std.math.asin (Zig's own implementation; Zig has no asin
// builtin). Output goes through libc printf. Zig is built without fast-math
// flags.
const std = @import("std");

fn haversine(lat1: f64, lon1: f64, lat2: f64, lon2: f64) f64 {
    const earth_radius: f64 = 6371.0;
    const half_dlat = (lat2 - lat1) / 2.0;
    const half_dlon = (lon2 - lon1) / 2.0;
    const a = @sin(half_dlat) * @sin(half_dlat) + @cos(lat1) * @cos(lat2) * @sin(half_dlon) * @sin(half_dlon);
    return earth_radius * 2.0 * std.math.asin(@sqrt(a));
}

fn runGreatCircle(n: i64) f64 {
    const pi: f64 = 3.141592653589793;
    const golden_ratio: f64 = 1.618033988749895;
    const n_f: f64 = @floatFromInt(n);
    var total_distance: f64 = 0.0;

    // Generate pairs using golden ratio spiral on sphere
    var i: i64 = 0;
    while (i < n) : (i += 1) {
        // Point 1 from golden spiral
        const i_f: f64 = @floatFromInt(i);
        const t1 = i_f / n_f;
        const lat1 = std.math.asin(2.0 * t1 - 1.0);
        const lon1 = 2.0 * pi * golden_ratio * i_f;

        // Point 2 from offset golden spiral
        const j_f: f64 = @floatFromInt(i + 1);
        const t2 = j_f / n_f;
        const lat2 = std.math.asin(2.0 * t2 - 1.0);
        const lon2 = 2.0 * pi * golden_ratio * j_f;

        total_distance += haversine(lat1, lon1, lat2, lon2);
    }
    return total_distance;
}

pub fn main() void {
    const n: i64 = 20_000_000;
    _ = std.c.printf("Checksum: %.9f\n", runGreatCircle(n));
}
