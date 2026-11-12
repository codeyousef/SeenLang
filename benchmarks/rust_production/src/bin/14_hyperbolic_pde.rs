// Hyperbolic PDE Solver Benchmark
// Port of the Seen reference benchmarks/production/14_hyperbolic_pde.seen.
// Parameters: grid_size = 10,000, timesteps = 4,000, dt = 0.0001; three
// Vec<f64> grids (u, v, u_new). Checksum = sum over the final grid of
// u + ln(|u| + 1).
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none in algorithm. cosh/sinh/tanh/exp/ln come from
// the platform libm via f64 methods; strict IEEE evaluation (no fast-math).

fn run_hyperbolic_pde(grid_size: usize, timesteps: usize) -> f64 {
    // Initialize grid: catenary initial shape y = cosh(x) - 1
    let dx = 4.0 / grid_size as f64;
    let dt = 0.0001;

    let mut u: Vec<f64> = vec![0.0; grid_size];
    let mut v: Vec<f64> = vec![0.0; grid_size];
    let mut u_new: Vec<f64> = vec![0.0; grid_size];

    // Set initial condition: catenary centered in domain
    for i in 0..grid_size {
        let x = -2.0 + i as f64 * dx;
        u[i] = x.cosh() - 1.0;
        v[i] = 0.0;
    }

    // Time-stepping loop
    for t in 0..timesteps {
        let time = t as f64 * dt;

        // Interior points update
        for j in 1..grid_size - 1 {
            let x = -2.0 + j as f64 * dx;

            // Catenary restoring force: cosh(x)
            let catenary_force = x.cosh() - u[j];

            // Tension term using sinh: sinh(x)/x gives tension profile
            let mut tension = 1.0;
            if x.abs() > 0.0001 {
                tension = x.sinh() / x;
            }

            // Damping using tanh (saturates at +-1)
            let damping = 0.0 - 0.1 * v[j].tanh();

            // Thermal decay using exp
            let thermal = (0.0 - 0.01 * time).exp();

            // Laplacian (second derivative)
            let laplacian = (u[j + 1] - 2.0 * u[j] + u[j - 1]) / (dx * dx);

            // Update velocity and position
            let accel = tension * laplacian + catenary_force * thermal + damping;
            v[j] += accel * dt;
            u_new[j] = u[j] + v[j] * dt;
        }

        // Boundary conditions: fixed ends
        u_new[0] = (-2.0f64).cosh() - 1.0;
        u_new[grid_size - 1] = 2.0f64.cosh() - 1.0;

        // Copy u_new -> u
        for k in 0..grid_size {
            u[k] = u_new[k];
        }
    }

    // Compute checksum: sum of final grid values plus some ln evaluations
    let mut checksum = 0.0;
    for m in 0..grid_size {
        checksum += u[m];
        // Also exercise ln on positive values
        let abs_val = u[m].abs() + 1.0;
        checksum += abs_val.ln();
    }

    checksum
}

fn main() {
    let grid_size = 10_000;
    let timesteps = 4_000;
    println!("Checksum: {:.9}", run_hyperbolic_pde(grid_size, timesteps));
}
