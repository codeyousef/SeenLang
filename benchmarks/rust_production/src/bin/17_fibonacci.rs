// Fibonacci Benchmark
// Port of the Seen reference benchmarks/production/17_fibonacci.seen.
// Parameters: n = 4,000,000,000; iterative sum of the first n Fibonacci
// numbers on 64-bit signed integers. Both the sum and the Fibonacci terms
// wrap modulo 2^64 (two's complement), written explicitly with wrapping_add.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none.

fn benchmark_fib(n: i64) -> i64 {
    let mut a: i64 = 0;
    let mut b: i64 = 1;
    let mut sum: i64 = 0;
    for _ in 0..n {
        sum = sum.wrapping_add(a);
        let c = a.wrapping_add(b);
        a = b;
        b = c;
    }
    sum
}

fn main() {
    let n: i64 = 4_000_000_000;
    println!("Checksum: {}", benchmark_fib(n));
}
