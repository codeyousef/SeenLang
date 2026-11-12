// Spectral Norm Benchmark -- Zig port of the Seen reference
// benchmarks/production/11_spectral_norm.seen.
//
// Parameters: n = 5500, 10 power iterations (each: A^T A applied twice).
// Vectors are contiguous f64 arrays; matrix entries are computed on the fly
// with 64-bit integer arithmetic. Checksum = sqrt(u.v / v.v).
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: memory comes from std.heap.c_allocator (libc malloc);
// output goes through libc printf. Zig is built without fast-math flags.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn evalA(i: i64, j: i64) f64 {
    const ij = i + j;
    const denom = @divTrunc(ij * (ij + 1), 2) + i + 1;
    return 1.0 / @as(f64, @floatFromInt(denom));
}

fn multiplyAv(v: []const f64, out: []f64, n: usize) void {
    for (0..n) |i| {
        var sum: f64 = 0.0;
        for (0..n) |j| {
            sum += evalA(@intCast(i), @intCast(j)) * v[j];
        }
        out[i] = sum;
    }
}

fn multiplyAtv(v: []const f64, out: []f64, n: usize) void {
    for (0..n) |i| {
        var sum: f64 = 0.0;
        for (0..n) |j| {
            sum += evalA(@intCast(j), @intCast(i)) * v[j];
        }
        out[i] = sum;
    }
}

fn multiplyAtAv(v: []const f64, out: []f64, tmp: []f64, n: usize) void {
    multiplyAv(v, tmp, n);
    multiplyAtv(tmp, out, n);
}

fn filled(n: usize, value: f64) ![]f64 {
    const data = try allocator.alloc(f64, n);
    @memset(data, value);
    return data;
}

fn runSpectralNorm(n: usize) !f64 {
    const u = try filled(n, 1.0);
    defer allocator.free(u);
    const v = try filled(n, 0.0);
    defer allocator.free(v);
    const tmp = try filled(n, 0.0);
    defer allocator.free(tmp);

    for (0..10) |_| {
        multiplyAtAv(u, v, tmp, n);
        multiplyAtAv(v, u, tmp, n);
    }

    var vbv: f64 = 0.0;
    var vv: f64 = 0.0;
    for (0..n) |i| {
        vbv += u[i] * v[i];
        vv += v[i] * v[i];
    }
    return @sqrt(vbv / vv);
}

pub fn main() !void {
    const n: usize = 5500;
    _ = std.c.printf("Checksum: %.9f\n", try runSpectralNorm(n));
}
