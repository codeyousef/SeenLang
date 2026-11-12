// N-Body Simulation Benchmark
// Port of the Seen reference benchmarks/production/05_nbody.seen.
// Parameters: 5 bodies, dt = 0.01, 20,000,000 steps. Body state lives in
// seven heap-allocated parallel arrays (std::vector<double> of length 5,
// matching Seen's Array<Float>), with loop-based pair interactions.
// Checksum = final system energy.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using Vec = std::vector<double>;

static void advance(Vec& bx, Vec& by, Vec& bz, Vec& bvx, Vec& bvy, Vec& bvz, const Vec& bmass,
                    double dt, int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        for (int64_t j = i + 1; j < n; j++) {
            const double dx = bx[i] - bx[j];
            const double dy = by[i] - by[j];
            const double dz = bz[i] - bz[j];

            const double dist_sq = dx * dx + dy * dy + dz * dz;
            const double dist = std::sqrt(dist_sq);
            const double mag = dt / (dist_sq * dist);

            const double mj_mag = bmass[j] * mag;
            const double mi_mag = bmass[i] * mag;

            bvx[i] = bvx[i] - dx * mj_mag;
            bvy[i] = bvy[i] - dy * mj_mag;
            bvz[i] = bvz[i] - dz * mj_mag;

            bvx[j] = bvx[j] + dx * mi_mag;
            bvy[j] = bvy[j] + dy * mi_mag;
            bvz[j] = bvz[j] + dz * mi_mag;
        }
    }

    for (int64_t k = 0; k < n; k++) {
        bx[k] = bx[k] + dt * bvx[k];
        by[k] = by[k] + dt * bvy[k];
        bz[k] = bz[k] + dt * bvz[k];
    }
}

static double energy(const Vec& bx, const Vec& by, const Vec& bz, const Vec& bvx, const Vec& bvy,
                     const Vec& bvz, const Vec& bmass, int64_t n) {
    double e = 0.0;

    for (int64_t i = 0; i < n; i++) {
        e = e + 0.5 * bmass[i] * (bvx[i] * bvx[i] + bvy[i] * bvy[i] + bvz[i] * bvz[i]);

        for (int64_t j = i + 1; j < n; j++) {
            const double dx = bx[i] - bx[j];
            const double dy = by[i] - by[j];
            const double dz = bz[i] - bz[j];

            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            e = e - (bmass[i] * bmass[j]) / distance;
        }
    }

    return e;
}

static void offset_momentum(Vec& bvx, Vec& bvy, Vec& bvz, const Vec& bmass, int64_t n,
                            double solar_mass) {
    double px = 0.0;
    double py = 0.0;
    double pz = 0.0;

    for (int64_t i = 0; i < n; i++) {
        px = px + bvx[i] * bmass[i];
        py = py + bvy[i] * bmass[i];
        pz = pz + bvz[i] * bmass[i];
    }

    bvx[0] = 0.0 - px / solar_mass;
    bvy[0] = 0.0 - py / solar_mass;
    bvz[0] = 0.0 - pz / solar_mass;
}

static void init_bodies(Vec& bx, Vec& by, Vec& bz, Vec& bvx, Vec& bvy, Vec& bvz, Vec& bmass,
                        double solar_mass, double days_per_year) {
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
    by[1] = 0.0 - 1.16032004402742839e+00;
    bz[1] = 0.0 - 1.03622044471123109e-01;
    bvx[1] = 1.66007664274403694e-03 * days_per_year;
    bvy[1] = 7.69901118419740425e-03 * days_per_year;
    bvz[1] = 0.0 - 6.90460016972063023e-05 * days_per_year;
    bmass[1] = 9.54791938424326609e-04 * solar_mass;

    // Saturn
    bx[2] = 8.34336671824457987e+00;
    by[2] = 4.12479856412430479e+00;
    bz[2] = 0.0 - 4.03523417114321381e-01;
    bvx[2] = 0.0 - 2.76742510726862411e-03 * days_per_year;
    bvy[2] = 4.99852801234917238e-03 * days_per_year;
    bvz[2] = 2.30417297573763929e-05 * days_per_year;
    bmass[2] = 2.85885980666130812e-04 * solar_mass;

    // Uranus
    bx[3] = 1.28943695621391310e+01;
    by[3] = 0.0 - 1.51111514016986312e+01;
    bz[3] = 0.0 - 2.23307578892655734e-01;
    bvx[3] = 2.96460137564761618e-03 * days_per_year;
    bvy[3] = 2.37847173959480950e-03 * days_per_year;
    bvz[3] = 0.0 - 2.96589568540237556e-05 * days_per_year;
    bmass[3] = 4.36624404335156298e-05 * solar_mass;

    // Neptune
    bx[4] = 1.53796971148509165e+01;
    by[4] = 0.0 - 2.59193146099879641e+01;
    bz[4] = 1.79258772950371181e-01;
    bvx[4] = 2.68067772490389322e-03 * days_per_year;
    bvy[4] = 1.62824170038242295e-03 * days_per_year;
    bvz[4] = 0.0 - 9.51592254519715870e-05 * days_per_year;
    bmass[4] = 5.15138902046611451e-05 * solar_mass;
}

int main() {
    const double solar_mass = 4.0 * 3.141592653589793 * 3.141592653589793;
    const double days_per_year = 365.24;
    const double dt = 0.01;
    const int64_t n = 5;
    const int64_t num_steps = 20000000;

    Vec bx(n, 0.0);
    Vec by(n, 0.0);
    Vec bz(n, 0.0);
    Vec bvx(n, 0.0);
    Vec bvy(n, 0.0);
    Vec bvz(n, 0.0);
    Vec bmass(n, 0.0);

    init_bodies(bx, by, bz, bvx, bvy, bvz, bmass, solar_mass, days_per_year);
    offset_momentum(bvx, bvy, bvz, bmass, n, solar_mass);
    for (int64_t i = 0; i < num_steps; i++) {
        advance(bx, by, bz, bvx, bvy, bvz, bmass, dt, n);
    }
    std::printf("Checksum: %.9f\n", energy(bx, by, bz, bvx, bvy, bvz, bmass, n));
    return 0;
}
