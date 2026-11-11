// HTTP Echo Benchmark
// Port of the Seen reference benchmarks/production/10_http_echo.seen.
// Parameters: n = 20,000,000 simulated responses; each is header prefix +
// echoed body + request sequence number + suffix appended into a reused String buffer that is cleared
// per request. checksum += len + byte at (i % len) per response.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: Seen materializes a fresh contiguous string per
// request (StringBuilder.toString) and releases it; in Rust the reused String
// buffer already is the contiguous string, so no extra copy/allocation is
// made per request.

use std::fmt::Write;

fn benchmark_http(n: i64) -> i64 {
    let test_data = "{\"user\":\"test\",\"action\":\"ping\",\"timestamp\":1234567890}";
    let prefix = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nServer: Seen/1.0\r\n\r\n{\"echo\":\"";
    let middle = "\",\"seq\":";
    let suffix = "}";
    let mut sb = String::new();
    let mut checksum: i64 = 0;
    for i in 0..n {
        sb.clear();
        sb.push_str(prefix);
        sb.push_str(test_data);
        sb.push_str(middle);
        write!(sb, "{}", i).unwrap();
        sb.push_str(suffix);
        let text = sb.as_bytes();
        let len = text.len();
        checksum += len as i64 + text[i as usize % len] as i64;
    }
    checksum
}

fn main() {
    let n: i64 = 20_000_000;
    println!("Checksum: {}", benchmark_http(n));
}
