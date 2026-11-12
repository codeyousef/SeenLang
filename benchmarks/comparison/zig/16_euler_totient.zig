// Euler Totient (Number Theory) Benchmark -- Zig port of the Seen reference
// benchmarks/production/16_euler_totient.seen.
//
// Parameters: limit = 10000. phi(n) is computed by brute force, counting
// k in [1, n) with gcd(k, n) == 1 (Euclid with 64-bit signed remainder).
// Checksum = sum of phi(n) for n = 1..limit.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: output goes through libc printf.
const std = @import("std");

fn gcd(a: i64, b: i64) i64 {
    var x = a;
    var y = b;
    while (y > 0) {
        const temp = y;
        y = @rem(x, y);
        x = temp;
    }
    return x;
}

fn eulerTotient(n: i64) i64 {
    var count: i64 = 0;
    var k: i64 = 1;
    while (k < n) : (k += 1) {
        if (gcd(k, n) == 1) count += 1;
    }
    return count;
}

fn runTotientSum(limit: i64) i64 {
    var total: i64 = 0;
    var n: i64 = 1;
    while (n <= limit) : (n += 1) {
        total += eulerTotient(n);
    }
    return total;
}

pub fn main() void {
    const n: i64 = 10000;
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, runTotientSum(n)));
}
