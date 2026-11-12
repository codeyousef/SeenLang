// N-Body Simulation Benchmark -- Zig port of the Seen reference
// benchmarks/production/05_nbody.seen.
//
// Parameters: 5 bodies (Sun + 4 gas giants), dt = 0.01, 20,000,000 steps.
// Body state lives in seven separate heap-allocated f64 arrays of length n
// (structure-of-arrays, like Seen's Array<Float>), with n passed at run time.
// Checksum = total energy after the last step.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: memory comes from std.heap.c_allocator (libc malloc);
// output goes through libc printf. Zig is built without fast-math flags.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn advance(bx: []f64, by: []f64, bz: []f64, bvx: []f64, bvy: []f64, bvz: []f64, bmass: []const f64, dt: f64, n: usize) void {
    for (0..n) |i| {
        for (i + 1..n) |j| {
            const dx = bx[i] - bx[j];
            const dy = by[i] - by[j];
            const dz = bz[i] - bz[j];

            const dist_sq = dx * dx + dy * dy + dz * dz;
            const dist = @sqrt(dist_sq);
            const mag = dt / (dist_sq * dist);

            const mj_mag = bmass[j] * mag;
            const mi_mag = bmass[i] * mag;

            bvx[i] -= dx * mj_mag;
            bvy[i] -= dy * mj_mag;
            bvz[i] -= dz * mj_mag;

            bvx[j] += dx * mi_mag;
            bvy[j] += dy * mi_mag;
            bvz[j] += dz * mi_mag;
        }
    }

    for (0..n) |k| {
        bx[k] += dt * bvx[k];
        by[k] += dt * bvy[k];
        bz[k] += dt * bvz[k];
    }
}

fn energy(bx: []const f64, by: []const f64, bz: []const f64, bvx: []const f64, bvy: []const f64, bvz: []const f64, bmass: []const f64, n: usize) f64 {
    var e: f64 = 0.0;
    for (0..n) |i| {
        e += 0.5 * bmass[i] * (bvx[i] * bvx[i] + bvy[i] * bvy[i] + bvz[i] * bvz[i]);
        for (i + 1..n) |j| {
            const dx = bx[i] - bx[j];
            const dy = by[i] - by[j];
            const dz = bz[i] - bz[j];

            const distance = @sqrt(dx * dx + dy * dy + dz * dz);
            e -= (bmass[i] * bmass[j]) / distance;
        }
    }
    return e;
}

fn offsetMomentum(bvx: []f64, bvy: []f64, bvz: []f64, bmass: []const f64, n: usize, solar_mass: f64) void {
    var px: f64 = 0.0;
    var py: f64 = 0.0;
    var pz: f64 = 0.0;
    for (0..n) |i| {
        px += bvx[i] * bmass[i];
        py += bvy[i] * bmass[i];
        pz += bvz[i] * bmass[i];
    }
    bvx[0] = 0.0 - px / solar_mass;
    bvy[0] = 0.0 - py / solar_mass;
    bvz[0] = 0.0 - pz / solar_mass;
}

fn initBodies(bx: []f64, by: []f64, bz: []f64, bvx: []f64, bvy: []f64, bvz: []f64, bmass: []f64, solar_mass: f64, days_per_year: f64) void {
    // Sun
    bx[0] = 0.0;
    by[0] = 0.0;
    bz[0] = 0.0;
    bvx[0] = 0.0;
    bvy[0] = 0.0;
    bvz[0] = 0.0;
    bmass[0] = solar_mass;

    // Jupiter
    bx[1] = 4.84143144246472090e+00;
    by[1] = -1.16032004402742839e+00;
    bz[1] = -1.03622044471123109e-01;
    bvx[1] = 1.66007664274403694e-03 * days_per_year;
    bvy[1] = 7.69901118419740425e-03 * days_per_year;
    bvz[1] = 0.0 - 6.90460016972063023e-05 * days_per_year;
    bmass[1] = 9.54791938424326609e-04 * solar_mass;

    // Saturn
    bx[2] = 8.34336671824457987e+00;
    by[2] = 4.12479856412430479e+00;
    bz[2] = -4.03523417114321381e-01;
    bvx[2] = 0.0 - 2.76742510726862411e-03 * days_per_year;
    bvy[2] = 4.99852801234917238e-03 * days_per_year;
    bvz[2] = 2.30417297573763929e-05 * days_per_year;
    bmass[2] = 2.85885980666130812e-04 * solar_mass;

    // Uranus
    bx[3] = 1.28943695621391310e+01;
    by[3] = -1.51111514016986312e+01;
    bz[3] = -2.23307578892655734e-01;
    bvx[3] = 2.96460137564761618e-03 * days_per_year;
    bvy[3] = 2.37847173959480950e-03 * days_per_year;
    bvz[3] = 0.0 - 2.96589568540237556e-05 * days_per_year;
    bmass[3] = 4.36624404335156298e-05 * solar_mass;

    // Neptune
    bx[4] = 1.53796971148509165e+01;
    by[4] = -2.59193146099879641e+01;
    bz[4] = 1.79258772950371181e-01;
    bvx[4] = 2.68067772490389322e-03 * days_per_year;
    bvy[4] = 1.62824170038242295e-03 * days_per_year;
    bvz[4] = 0.0 - 9.51592254519715870e-05 * days_per_year;
    bmass[4] = 5.15138902046611451e-05 * solar_mass;
}

fn zeroed(n: usize) ![]f64 {
    const data = try allocator.alloc(f64, n);
    @memset(data, 0.0);
    return data;
}

pub fn main() !void {
    const solar_mass: f64 = 4.0 * 3.141592653589793 * 3.141592653589793;
    const days_per_year: f64 = 365.24;
    const dt: f64 = 0.01;
    const n: usize = 5;
    const num_steps: usize = 20_000_000;

    const bx = try zeroed(n);
    defer allocator.free(bx);
    const by = try zeroed(n);
    defer allocator.free(by);
    const bz = try zeroed(n);
    defer allocator.free(bz);
    const bvx = try zeroed(n);
    defer allocator.free(bvx);
    const bvy = try zeroed(n);
    defer allocator.free(bvy);
    const bvz = try zeroed(n);
    defer allocator.free(bvz);
    const bmass = try zeroed(n);
    defer allocator.free(bmass);

    initBodies(bx, by, bz, bvx, bvy, bvz, bmass, solar_mass, days_per_year);
    offsetMomentum(bvx, bvy, bvz, bmass, n, solar_mass);
    for (0..num_steps) |_| {
        advance(bx, by, bz, bvx, bvy, bvz, bmass, dt, n);
    }

    _ = std.c.printf("Checksum: %.9f\n", energy(bx, by, bz, bvx, bvy, bvz, bmass, n));
}
