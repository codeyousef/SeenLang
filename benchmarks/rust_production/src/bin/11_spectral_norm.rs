// Spectral Norm Benchmark
// Port of the Seen reference benchmarks/production/11_spectral_norm.seen.
// Parameters: n = 5500, 10 power iterations (20 AtAv products); vectors are
// Vec<f64> (Seen Array<Float>); matrix entries are computed on the fly with
// 64-bit integer arithmetic. Checksum = sqrt(vBv / vv).
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none in algorithm (strict IEEE evaluation, no
// fast-math, so the row sums are not reassociated).

fn eval_a(i: i64, j: i64) -> f64 {
    let ij = i + j;
    let denom = ij * (ij + 1) / 2 + i + 1;
    1.0 / denom as f64
}

fn multiply_av(v: &[f64], out: &mut [f64], n: usize) {
    for i in 0..n {
        let mut sum = 0.0;
        for j in 0..n {
            sum += eval_a(i as i64, j as i64) * v[j];
        }
        out[i] = sum;
    }
}

fn multiply_atv(v: &[f64], out: &mut [f64], n: usize) {
    for i in 0..n {
        let mut sum = 0.0;
        for j in 0..n {
            sum += eval_a(j as i64, i as i64) * v[j];
        }
        out[i] = sum;
    }
}

fn multiply_atav(v: &[f64], out: &mut [f64], tmp: &mut [f64], n: usize) {
    multiply_av(v, tmp, n);
    multiply_atv(tmp, out, n);
}

fn run_spectral_norm(n: usize) -> f64 {
    let mut u: Vec<f64> = vec![1.0; n];
    let mut v: Vec<f64> = vec![0.0; n];
    let mut tmp: Vec<f64> = vec![0.0; n];

    for _ in 0..10 {
        multiply_atav(&u, &mut v, &mut tmp, n);
        multiply_atav(&v, &mut u, &mut tmp, n);
    }

    let mut vbv = 0.0;
    let mut vv = 0.0;
    for i in 0..n {
        vbv += u[i] * v[i];
        vv += v[i] * v[i];
    }

    (vbv / vv).sqrt()
}

fn main() {
    let n = 5500;
    println!("Checksum: {:.9}", run_spectral_norm(n));
}
