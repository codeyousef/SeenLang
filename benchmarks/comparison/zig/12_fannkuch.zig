// Fannkuch-Redux Benchmark -- Zig port of the Seen reference
// benchmarks/production/12_fannkuch.seen.
//
// Parameters: N = 11. The permutation and count arrays are heap-allocated
// arrays of 64-bit integers (Seen's Array<Int>). Prints `Max flips: N`, then
// `Checksum: <alternating flip sum * 1000 + max flips>`.
//
// Protocol: the workload runs exactly once; the external runner measures
// process wall time and peak RSS.
//
// Differences from Seen: the result pair is returned as a struct instead of
// being written into a two-element out array; memory comes from
// std.heap.c_allocator (libc malloc); output goes through libc printf.
const std = @import("std");

const allocator = std.heap.c_allocator;

const FannkuchResult = struct {
    checksum: i64,
    max_flips: i64,
};

fn zeroed(n: usize) ![]i64 {
    const data = try allocator.alloc(i64, n);
    @memset(data, 0);
    return data;
}

fn runFannkuch(n: usize) !FannkuchResult {
    const perm = try zeroed(n);
    defer allocator.free(perm);
    const perm1 = try zeroed(n);
    defer allocator.free(perm1);
    const count = try zeroed(n);
    defer allocator.free(count);

    for (perm1, 0..) |*slot, idx| slot.* = @intCast(idx);

    var max_flips: i64 = 0;
    var checksum: i64 = 0;
    var perm_count: i64 = 0;
    var r: usize = n;

    while (true) {
        // Decrement r, setting count[r-1] = r
        while (r != 1) {
            count[r - 1] = @intCast(r);
            r -= 1;
        }

        // Copy perm1 to perm
        for (0..n) |ci| {
            perm[ci] = perm1[ci];
        }

        // Count flips
        var flips: i64 = 0;
        var k = perm[0];
        while (k != 0) {
            // Reverse perm[0..k]
            var lo: usize = 0;
            var hi: usize = @intCast(k);
            while (lo < hi) {
                std.mem.swap(i64, &perm[lo], &perm[hi]);
                lo += 1;
                hi -= 1;
            }
            flips += 1;
            k = perm[0];
        }

        if (flips > max_flips) max_flips = flips;

        if (@rem(perm_count, 2) == 0) {
            checksum += flips;
        } else {
            checksum -= flips;
        }

        perm_count += 1;

        // Generate next permutation
        r = 1;
        while (true) {
            if (r >= n) {
                // All permutations done
                return .{ .checksum = checksum, .max_flips = max_flips };
            }

            const perm0 = perm1[0];
            for (0..r) |pi| {
                perm1[pi] = perm1[pi + 1];
            }
            perm1[r] = perm0;

            count[r] -= 1;
            if (count[r] > 0) break;
            r += 1;
        }
    }
}

pub fn main() !void {
    const n: usize = 11;
    const result = try runFannkuch(n);
    _ = std.c.printf("Max flips: %lld\n", @as(c_longlong, result.max_flips));
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, result.checksum * 1000 + result.max_flips));
}
