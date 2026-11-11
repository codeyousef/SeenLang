// JSON Serialization Benchmark
// Port of the Seen reference benchmarks/production/09_json_serialize.seen.
// Parameters: n = 5,000,000 objects serialized one at a time into a reused
// String buffer that is cleared per object. value = i * 0.125 (exact in
// binary) is written with exactly 6 fractional digits ("{:.6}").
// checksum += len + byte at (i % len) per object, so the bytes must really be
// produced.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: Seen materializes a fresh contiguous string per
// object (StringBuilder.toString) and releases it; in Rust the reused String
// buffer already is the contiguous string, so no extra copy/allocation is
// made per object.

use std::fmt::Write;

fn serialize_into(sb: &mut String, id: i64, value: f64, active: i64, tags_json: &str) {
    sb.push_str("{\"id\":");
    write!(sb, "{}", id).unwrap();
    sb.push_str(",\"name\":\"Object");
    write!(sb, "{}", id).unwrap();
    sb.push_str("\",\"value\":");
    write!(sb, "{:.6}", value).unwrap();
    if active != 0 {
        sb.push_str(",\"active\":true,\"tags\":[");
    } else {
        sb.push_str(",\"active\":false,\"tags\":[");
    }
    sb.push_str(tags_json);
    sb.push_str("]}");
}

fn benchmark_json(n: i64) -> i64 {
    let tags_json = "\"tag1\",\"tag2\",\"tag3\",\"tag4\",\"tag5\"";
    let mut sb = String::new();
    let mut checksum: i64 = 0;
    for i in 0..n {
        sb.clear();
        let active_val = 1 - (i - (i / 2) * 2);
        let value = i as f64 * 0.125;
        serialize_into(&mut sb, i, value, active_val, tags_json);
        let text = sb.as_bytes();
        let len = text.len();
        checksum += len as i64 + text[i as usize % len] as i64;
    }
    checksum
}

fn main() {
    let n: i64 = 5_000_000;
    println!("Checksum: {}", benchmark_json(n));
}
