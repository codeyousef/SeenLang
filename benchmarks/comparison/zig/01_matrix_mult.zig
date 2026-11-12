// Matrix Multiplication Benchmark (cache-blocked) -- Zig port of the Seen
// reference benchmarks/production/01_matrix_mult.seen.
//
// Parameters: size = 1024, block_size = 64, LCG seeds 12345 (A) / 67890 (B),
// one blocked multiply into a zeroed C, checksum = sum of all elements of C.
// Matrices are flat contiguous f64 arrays, like Seen's Array<Float>.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: memory comes from std.heap.c_allocator (libc malloc);
// output goes through libc printf. Zig is built without fast-math flags.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn matrixNew(size: usize) ![]f64 {
    const data = try allocator.alloc(f64, size * size);
    @memset(data, 0.0);
    return data;
}

fn matrixFillRandom(data: []f64, seed: i64) void {
    var current_seed: i64 = seed;
    for (data) |*slot| {
        // State stays below 2^31, so the product never overflows 64 bits.
        current_seed = @rem(current_seed * 1103515245 + 12345, 2147483647);
        if (current_seed < 0) current_seed = -current_seed;
        const value_int = @rem(current_seed, 10000);
        slot.* = @as(f64, @floatFromInt(value_int)) / 10000.0;
    }
}

fn matrixMultiply(a: []const f64, b: []const f64, c: []f64, size: usize) void {
    const block_size: usize = 64;

    var ii: usize = 0;
    while (ii < size) : (ii += block_size) {
        var jj: usize = 0;
        while (jj < size) : (jj += block_size) {
            var kk: usize = 0;
            while (kk < size) : (kk += block_size) {
                const i_end = @min(ii + block_size, size);
                const j_end = @min(jj + block_size, size);
                const k_end = @min(kk + block_size, size);

                var i: usize = ii;
                while (i < i_end) : (i += 1) {
                    var j: usize = jj;
                    while (j < j_end) : (j += 1) {
                        var sum: f64 = c[i * size + j];
                        var k: usize = kk;
                        while (k < k_end) : (k += 1) {
                            sum += a[i * size + k] * b[k * size + j];
                        }
                        c[i * size + j] = sum;
                    }
                }
            }
        }
    }
}

fn computeChecksum(data: []const f64) f64 {
    var sum: f64 = 0.0;
    for (data) |v| sum += v;
    return sum;
}

pub fn main() !void {
    const size: usize = 1024;
    const a = try matrixNew(size);
    defer allocator.free(a);
    const b = try matrixNew(size);
    defer allocator.free(b);
    const c = try matrixNew(size);
    defer allocator.free(c);

    matrixFillRandom(a, 12345);
    matrixFillRandom(b, 67890);
    matrixMultiply(a, b, c, size);

    _ = std.c.printf("Checksum: %.9f\n", computeChecksum(c));
}
