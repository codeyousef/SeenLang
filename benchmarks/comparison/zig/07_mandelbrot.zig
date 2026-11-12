// Mandelbrot Set Benchmark -- Zig port of the Seen reference
// benchmarks/production/07_mandelbrot.seen.
//
// Parameters: 4096 x 4096 pixels (a power of two, so the pixel coordinates are exact and the
// checksum cannot depend on whether a compiler fuses multiply-add), max_iter = 100, bailout |z|^2 > 4.0,
// domain x in [-2.5, 1.0], y in [-1.0, 1.0]. Pixel coordinates are computed
// as min + index * scale (scale precomputed), iteration counts and the
// checksum (sum of all iteration counts) are 64-bit integers. No image array.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: output goes through libc printf. Zig is built
// without fast-math flags.
const std = @import("std");

fn mandelbrotPixel(cx: f64, cy: f64, max_iter: i64) i64 {
    var zx: f64 = 0.0;
    var zy: f64 = 0.0;
    var iteration: i64 = 0;

    while (iteration < max_iter) : (iteration += 1) {
        const zx2 = zx * zx;
        const zy2 = zy * zy;

        if (zx2 + zy2 > 4.0) return iteration;

        const new_zy = 2.0 * zx * zy + cy;
        zx = zx2 - zy2 + cx;
        zy = new_zy;
    }
    return iteration;
}

fn computeMandelbrot(width: i64, height: i64, max_iter: i64) i64 {
    var checksum: i64 = 0;

    const x_min: f64 = -2.5;
    const x_max: f64 = 1.0;
    const y_min: f64 = -1.0;
    const y_max: f64 = 1.0;

    const x_scale = (x_max - x_min) / @as(f64, @floatFromInt(width));
    const y_scale = (y_max - y_min) / @as(f64, @floatFromInt(height));

    var y: i64 = 0;
    while (y < height) : (y += 1) {
        var x: i64 = 0;
        while (x < width) : (x += 1) {
            const cx = x_min + @as(f64, @floatFromInt(x)) * x_scale;
            const cy = y_min + @as(f64, @floatFromInt(y)) * y_scale;

            checksum += mandelbrotPixel(cx, cy, max_iter);
        }
    }
    return checksum;
}

pub fn main() void {
    const width: i64 = 4096;
    const height: i64 = 4096;
    const max_iter: i64 = 100;
    const checksum = computeMandelbrot(width, height, max_iter);
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
