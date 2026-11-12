// Discrete Fourier Transform (Power Spectrum) Benchmark -- Zig port of the
// Seen reference benchmarks/production/15_dft_spectrum.seen.
//
// Parameters: n = 8192 samples of a 3-sine signal (50, 120, 300 Hz), naive
// O(n^2) DFT over the first n/2 bins. Checksum, per bin:
// log10(power + 1) + sqrt(power), plus atan2(im, re) only when power > 1.0
// (the phase of a rounding-noise bin is arbitrary).
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: sin/cos/sqrt/log10 are Zig builtins (@sin, @cos,
// @sqrt, @log10; with -lc these resolve to the libc math library, as Seen's
// LLVM intrinsics do) and atan2 is std.math.atan2 (Zig's own implementation;
// Zig has no atan2 builtin). Memory comes from std.heap.c_allocator
// (libc malloc); output goes through libc printf. Zig is built without
// fast-math flags.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn zeroed(n: usize) ![]f64 {
    const data = try allocator.alloc(f64, n);
    @memset(data, 0.0);
    return data;
}

fn runDft(n: usize) !f64 {
    const two_pi: f64 = 6.283185307179586;
    const n_f: f64 = @floatFromInt(n);

    // Generate synthetic signal: sum of 3 sine waves
    const signal = try zeroed(n);
    defer allocator.free(signal);
    for (0..n) |i| {
        const t = @as(f64, @floatFromInt(i)) / n_f;
        // Frequencies: 50 Hz, 120 Hz, 300 Hz (sampled at n Hz)
        signal[i] = 1.0 * @sin(two_pi * 50.0 * t) + 0.5 * @sin(two_pi * 120.0 * t) + 0.3 * @sin(two_pi * 300.0 * t);
    }

    // Compute DFT: X[k] = sum_{n=0}^{N-1} x[n] * exp(-j*2pi*k*n/N)
    // Real part: sum x[n] * cos(2pi*k*n/N)
    // Imag part: -sum x[n] * sin(2pi*k*n/N)
    const half_n = n / 2;
    const dft_re = try zeroed(half_n);
    defer allocator.free(dft_re);
    const dft_im = try zeroed(half_n);
    defer allocator.free(dft_im);

    for (0..half_n) |k| {
        var re_sum: f64 = 0.0;
        var im_sum: f64 = 0.0;
        const k_f: f64 = @floatFromInt(k);
        for (0..n) |j| {
            const angle = two_pi * k_f * @as(f64, @floatFromInt(j)) / n_f;
            re_sum += signal[j] * @cos(angle);
            im_sum -= signal[j] * @sin(angle);
        }
        dft_re[k] = re_sum;
        dft_im[k] = im_sum;
    }

    // Power spectrum. The checksum is numerically well conditioned: log10 and
    // sqrt of every bin, and the phase only for bins that carry real signal.
    var checksum: f64 = 0.0;
    for (0..half_n) |m| {
        const power = dft_re[m] * dft_re[m] + dft_im[m] * dft_im[m];
        checksum += @log10(power + 1.0) + @sqrt(power);
        if (power > 1.0) {
            checksum += std.math.atan2(dft_im[m], dft_re[m]);
        }
    }
    return checksum;
}

pub fn main() !void {
    const n: usize = 8192;
    _ = std.c.printf("Checksum: %.9f\n", try runDft(n));
}
