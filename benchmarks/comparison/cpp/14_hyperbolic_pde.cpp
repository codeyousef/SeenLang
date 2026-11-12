// Hyperbolic PDE Solver Benchmark
// Port of the Seen reference benchmarks/production/14_hyperbolic_pde.seen.
// Parameters: grid_size = 10000, timesteps = 4000, dx = 4.0 / grid_size,
// dt = 0.0001. 1D catenary/cable equation using cosh, sinh, tanh, exp, fabs
// per grid point and log in the checksum; three std::vector<double> grids
// with an explicit u_new -> u copy every timestep.
// Checksum = sum over the final grid of u[m] + log(|u[m]| + 1).
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: none.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

static double run_hyperbolic_pde(int64_t grid_size, int64_t timesteps) {
    // Initialize grid: catenary initial shape y = cosh(x) - 1
    const double dx = 4.0 / static_cast<double>(grid_size);
    const double dt = 0.0001;

    std::vector<double> u(grid_size, 0.0);
    std::vector<double> v(grid_size, 0.0);
    std::vector<double> u_new(grid_size, 0.0);

    // Set initial condition: catenary centered in domain
    for (int64_t i = 0; i < grid_size; i++) {
        const double x = 0.0 - 2.0 + static_cast<double>(i) * dx;
        u[i] = std::cosh(x) - 1.0;
        v[i] = 0.0;
    }

    // Time-stepping loop
    for (int64_t t = 0; t < timesteps; t++) {
        const double time = static_cast<double>(t) * dt;

        // Interior points update
        for (int64_t j = 1; j < grid_size - 1; j++) {
            const double x = 0.0 - 2.0 + static_cast<double>(j) * dx;

            // Catenary restoring force: cosh(x)
            const double catenary_force = std::cosh(x) - u[j];

            // Tension term using sinh: sinh(x)/x gives tension profile
            double tension = 1.0;
            if (std::fabs(x) > 0.0001) {
                tension = std::sinh(x) / x;
            }

            // Damping using tanh (saturates at +-1)
            const double damping = 0.0 - 0.1 * std::tanh(v[j]);

            // Thermal decay using exp
            const double thermal = std::exp(0.0 - 0.01 * time);

            // Laplacian (second derivative)
            const double laplacian = (u[j + 1] - 2.0 * u[j] + u[j - 1]) / (dx * dx);

            // Update velocity and position
            const double accel = tension * laplacian + catenary_force * thermal + damping;
            v[j] = v[j] + accel * dt;
            u_new[j] = u[j] + v[j] * dt;
        }

        // Boundary conditions: fixed ends
        u_new[0] = std::cosh(0.0 - 2.0) - 1.0;
        u_new[grid_size - 1] = std::cosh(2.0) - 1.0;

        // Copy u_new -> u
        for (int64_t k = 0; k < grid_size; k++) {
            u[k] = u_new[k];
        }
    }

    // Compute checksum: sum of final grid values plus some ln evaluations
    double checksum = 0.0;
    for (int64_t m = 0; m < grid_size; m++) {
        checksum += u[m];
        // Also exercise ln on positive values
        const double abs_val = std::fabs(u[m]) + 1.0;
        checksum += std::log(abs_val);
    }

    return checksum;
}

int main() {
    const int64_t grid_size = 10000;
    const int64_t timesteps = 4000;
    std::printf("Checksum: %.9f\n", run_hyperbolic_pde(grid_size, timesteps));
    return 0;
}
