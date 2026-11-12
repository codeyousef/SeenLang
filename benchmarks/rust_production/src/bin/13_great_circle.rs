// Great-Circle Distance (Haversine) Benchmark
// Port of the Seen reference benchmarks/production/13_great_circle.seen.
// Parameters: n = 20,000,000 coordinate pairs from a golden-ratio spiral;
// checksum = sum of haversine distances (earth radius 6371 km).
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none in algorithm. sin/cos/asin come from the
// platform libm via f64 methods; strict IEEE evaluation (no fast-math).

fn haversine(lat1: f64, lon1: f64, lat2: f64, lon2: f64) -> f64 {
    let earth_radius = 6371.0;
    let half_dlat = (lat2 - lat1) / 2.0;
    let half_dlon = (lon2 - lon1) / 2.0;
    let a = half_dlat.sin() * half_dlat.sin()
        + lat1.cos() * lat2.cos() * half_dlon.sin() * half_dlon.sin();
    earth_radius * 2.0 * a.sqrt().asin()
}

fn run_great_circle(n: i64) -> f64 {
    let pi = 3.141592653589793;
    let golden_ratio = 1.618033988749895;
    let mut total_distance = 0.0;

    // Generate pairs using golden ratio spiral on sphere
    for i in 0..n {
        // Point 1 from golden spiral
        let t1 = i as f64 / n as f64;
        let lat1 = (2.0 * t1 - 1.0).asin();
        let lon1 = 2.0 * pi * golden_ratio * i as f64;

        // Point 2 from offset golden spiral
        let j = i + 1;
        let t2 = j as f64 / n as f64;
        let lat2 = (2.0 * t2 - 1.0).asin();
        let lon2 = 2.0 * pi * golden_ratio * j as f64;

        let dist = haversine(lat1, lon1, lat2, lon2);
        total_distance += dist;
    }

    total_distance
}

fn main() {
    let n: i64 = 20_000_000;
    println!("Checksum: {:.9}", run_great_circle(n));
}
