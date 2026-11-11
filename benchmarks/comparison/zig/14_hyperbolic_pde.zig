// Hyperbolic PDE Solver Benchmark -- Zig port of the Seen reference
// benchmarks/production/14_hyperbolic_pde.seen.
//
// Parameters: grid_size = 10000, timesteps = 4000, dx = 4.0 / grid_size,
// dt = 0.0001. Per interior point and step: cosh, sinh, tanh, exp. The new
// grid is copied back element by element each step. Checksum = sum over the
// final grid of u + ln(|u| + 1).
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: exp/log/fabs are Zig builtins (@exp, @log, @abs;
// with -lc exp/log resolve to the libc math library, as Seen's LLVM
// intrinsics do) and cosh/sinh/tanh are std.math functions (Zig's own
// implementations; Zig has no builtins for them). Memory comes from
// std.heap.c_allocator (libc malloc); output goes through libc printf.
// Zig is built without fast-math flags.
const std = @import("std");
const math = std.math;

const allocator = std.heap.c_allocator;

fn zeroed(n: usize) ![]f64 {
    const data = try allocator.alloc(f64, n);
    @memset(data, 0.0);
    return data;
}

fn runHyperbolicPde(grid_size: usize, timesteps: usize) !f64 {
    // Initialize grid: catenary initial shape y = cosh(x) - 1
    const dx: f64 = 4.0 / @as(f64, @floatFromInt(grid_size));
    const dt: f64 = 0.0001;

    const u = try zeroed(grid_size);
    defer allocator.free(u);
    const v = try zeroed(grid_size);
    defer allocator.free(v);
    const u_new = try zeroed(grid_size);
    defer allocator.free(u_new);

    // Set initial condition: catenary centered in domain
    for (0..grid_size) |i| {
        const x = -2.0 + @as(f64, @floatFromInt(i)) * dx;
        u[i] = math.cosh(x) - 1.0;
        v[i] = 0.0;
    }

    // Time-stepping loop
    for (0..timesteps) |t| {
        const time = @as(f64, @floatFromInt(t)) * dt;

        // Interior points update
        var j: usize = 1;
        while (j < grid_size - 1) : (j += 1) {
            const x = -2.0 + @as(f64, @floatFromInt(j)) * dx;

            // Catenary restoring force: cosh(x)
            const catenary_force = math.cosh(x) - u[j];

            // Tension term using sinh: sinh(x)/x gives tension profile
            var tension: f64 = 1.0;
            if (@abs(x) > 0.0001) {
                tension = math.sinh(x) / x;
            }

            // Damping using tanh (saturates at +-1)
            const damping = 0.0 - 0.1 * math.tanh(v[j]);

            // Thermal decay using exp
            const thermal = @exp(0.0 - 0.01 * time);

            // Laplacian (second derivative)
            const laplacian = (u[j + 1] - 2.0 * u[j] + u[j - 1]) / (dx * dx);

            // Update velocity and position
            const accel = tension * laplacian + catenary_force * thermal + damping;
            v[j] = v[j] + accel * dt;
            u_new[j] = u[j] + v[j] * dt;
        }

        // Boundary conditions: fixed ends
        u_new[0] = math.cosh(@as(f64, -2.0)) - 1.0;
        u_new[grid_size - 1] = math.cosh(@as(f64, 2.0)) - 1.0;

        // Copy u_new -> u
        for (0..grid_size) |k| {
            u[k] = u_new[k];
        }
    }

    // Compute checksum: sum of final grid values plus some ln evaluations
    var checksum: f64 = 0.0;
    for (0..grid_size) |m| {
        checksum += u[m];
        // Also exercise ln on positive values
        const abs_val = @abs(u[m]) + 1.0;
        checksum += @log(abs_val);
    }
    return checksum;
}

pub fn main() !void {
    const grid_size: usize = 10000;
    const timesteps: usize = 4000;
    _ = std.c.printf("Checksum: %.9f\n", try runHyperbolicPde(grid_size, timesteps));
}
