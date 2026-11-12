// Fibonacci Benchmark -- Zig port of the Seen reference
// benchmarks/production/17_fibonacci.seen.
//
// Parameters: n = 4,000,000,000 iterations of the iterative recurrence,
// summing the terms. Both the terms and the sum wrap modulo 2^64 (two's
// complement), so the wrapping operators +% / +%= are used exactly there.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: output goes through libc printf.
const std = @import("std");

fn benchmarkFib(n: i64) i64 {
    var a: i64 = 0;
    var b: i64 = 1;
    var sum: i64 = 0;
    var i: i64 = 0;
    while (i < n) : (i += 1) {
        sum +%= a;
        const c = a +% b;
        a = b;
        b = c;
    }
    return sum;
}

pub fn main() void {
    const n: i64 = 4_000_000_000;
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, benchmarkFib(n)));
}
