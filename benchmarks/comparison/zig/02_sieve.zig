// Sieve of Eratosthenes Benchmark -- Zig port of the Seen reference
// benchmarks/production/02_sieve.seen.
//
// Parameters: limit = 10,000,000, 10 repetitions. The flag array holds 64-bit
// integers (Seen's Array<Int>), primes are pushed one by one onto a growable
// array (std.ArrayList(i64)), and both arrays are freed every repetition.
// checksum += prime count + sum of primes, per repetition.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: memory comes from std.heap.c_allocator (libc malloc);
// output goes through libc printf.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn sieveOfEratosthenes(limit: usize) !std.ArrayList(i64) {
    const is_prime = try allocator.alloc(i64, limit + 1);
    defer allocator.free(is_prime);
    @memset(is_prime, 1);

    is_prime[0] = 0;
    is_prime[1] = 0;

    var p: usize = 2;
    while (p * p <= limit) : (p += 1) {
        if (is_prime[p] != 0) {
            var j: usize = p * p;
            while (j <= limit) : (j += p) {
                is_prime[j] = 0;
            }
        }
    }

    var primes: std.ArrayList(i64) = .empty;
    errdefer primes.deinit(allocator);
    var idx: usize = 2;
    while (idx <= limit) : (idx += 1) {
        if (is_prime[idx] != 0) {
            try primes.append(allocator, @intCast(idx));
        }
    }
    return primes;
}

fn computeChecksum(primes: []const i64) i64 {
    var sum: i64 = 0;
    for (primes) |p| sum += p;
    return sum;
}

pub fn main() !void {
    const limit: usize = 10_000_000;
    const reps: usize = 10;
    var checksum: i64 = 0;
    for (0..reps) |_| {
        var primes = try sieveOfEratosthenes(limit);
        defer primes.deinit(allocator);
        checksum += @as(i64, @intCast(primes.items.len)) + computeChecksum(primes.items);
    }
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
