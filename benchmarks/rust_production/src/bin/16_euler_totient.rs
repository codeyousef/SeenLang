// Euler Totient (Number Theory) Benchmark
// Port of the Seen reference benchmarks/production/16_euler_totient.seen.
// Parameters: sum of phi(n) for n = 1..=10,000, each phi computed by brute
// force with a Euclidean GCD on 64-bit signed integers.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none.

fn gcd(a: i64, b: i64) -> i64 {
    let mut x = a;
    let mut y = b;
    while y > 0 {
        let temp = y;
        y = x % y;
        x = temp;
    }
    x
}

fn euler_totient(n: i64) -> i64 {
    let mut count = 0;
    for k in 1..n {
        if gcd(k, n) == 1 {
            count += 1;
        }
    }
    count
}

fn run_totient_sum(limit: i64) -> i64 {
    let mut total = 0;
    for n in 1..=limit {
        total += euler_totient(n);
    }
    total
}

fn main() {
    let n: i64 = 10_000;
    println!("Checksum: {}", run_totient_sum(n));
}
