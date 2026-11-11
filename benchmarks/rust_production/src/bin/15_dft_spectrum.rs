// Discrete Fourier Transform (Power Spectrum) Benchmark
// Port of the Seen reference benchmarks/production/15_dft_spectrum.seen.
// Parameters: n = 8192 samples of a 3-sine signal (50, 120, 300 Hz), naive
// O(N^2) DFT over n/2 bins. Checksum (well conditioned): for every bin
// log10(power + 1) + sqrt(power), plus atan2(im, re) only when power > 1.0.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none in algorithm. sin/cos/atan2/log10 come from the
// platform libm via f64 methods; strict IEEE evaluation (no fast-math).

fn run_dft(n: usize) -> f64 {
    let two_pi = 6.283185307179586;

    // Generate synthetic signal: sum of 3 sine waves
    let mut signal: Vec<f64> = vec![0.0; n];
    for i in 0..n {
        let t = i as f64 / n as f64;
        // Frequencies: 50 Hz, 120 Hz, 300 Hz (sampled at n Hz)
        signal[i] = 1.0 * (two_pi * 50.0 * t).sin()
            + 0.5 * (two_pi * 120.0 * t).sin()
            + 0.3 * (two_pi * 300.0 * t).sin();
    }

    // Compute DFT: X[k] = sum_{n=0}^{N-1} x[n] * exp(-j*2pi*k*n/N)
    // Real part: sum x[n] * cos(2pi*k*n/N)
    // Imag part: -sum x[n] * sin(2pi*k*n/N)
    let half_n = n / 2;
    let mut dft_re: Vec<f64> = vec![0.0; half_n];
    let mut dft_im: Vec<f64> = vec![0.0; half_n];

    for k in 0..half_n {
        let mut re_sum = 0.0;
        let mut im_sum = 0.0;
        for j in 0..n {
            let angle = two_pi * k as f64 * j as f64 / n as f64;
            re_sum += signal[j] * angle.cos();
            im_sum -= signal[j] * angle.sin();
        }
        dft_re[k] = re_sum;
        dft_im[k] = im_sum;
    }

    // Power spectrum. The checksum is numerically well conditioned: log10 and
    // sqrt of every bin, and the phase only for bins that carry real signal
    // (phase of a rounding-noise bin is arbitrary and would differ by platform).
    let mut checksum = 0.0;
    for m in 0..half_n {
        let power = dft_re[m] * dft_re[m] + dft_im[m] * dft_im[m];
        checksum += (power + 1.0).log10() + power.sqrt();
        if power > 1.0 {
            checksum += dft_im[m].atan2(dft_re[m]);
        }
    }
    checksum
}

fn main() {
    let n = 8192;
    println!("Checksum: {:.9}", run_dft(n));
}
