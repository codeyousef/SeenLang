// Matrix Multiplication Benchmark (SGEMM)
// Port of the Seen reference benchmarks/production/01_matrix_mult.seen.
// Parameters: size = 1024, block_size = 64, seeds 12345 / 67890; one blocked
// multiply into a zeroed C. Matrices are flat Vec<f64> (Seen Array<Float>).
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none in algorithm. Rust evaluates floating point
// strictly (no fast-math), so the inner dot product is not reassociated.

fn matrix_new(size: usize) -> Vec<f64> {
    vec![0.0; size * size]
}

fn matrix_fill_random(data: &mut [f64], seed: i64) {
    let mut current_seed = seed;
    for value in data.iter_mut() {
        current_seed = (current_seed * 1103515245 + 12345) % 2147483647;
        if current_seed < 0 {
            current_seed = -current_seed;
        }
        let value_int = current_seed % 10000;
        *value = value_int as f64 / 10000.0;
    }
}

fn matrix_multiply(a: &[f64], b: &[f64], c: &mut [f64], size: usize) {
    let block_size = 64;

    let mut ii = 0;
    while ii < size {
        let mut jj = 0;
        while jj < size {
            let mut kk = 0;
            while kk < size {
                let i_end = (ii + block_size).min(size);
                let j_end = (jj + block_size).min(size);
                let k_end = (kk + block_size).min(size);

                for i in ii..i_end {
                    for j in jj..j_end {
                        let mut sum = c[i * size + j];
                        for k in kk..k_end {
                            sum += a[i * size + k] * b[k * size + j];
                        }
                        c[i * size + j] = sum;
                    }
                }

                kk += block_size;
            }
            jj += block_size;
        }
        ii += block_size;
    }
}

fn compute_checksum(data: &[f64]) -> f64 {
    let mut sum = 0.0;
    for &v in data {
        sum += v;
    }
    sum
}

fn main() {
    let size = 1024;
    let mut a = matrix_new(size);
    let mut b = matrix_new(size);
    let mut c = matrix_new(size);
    matrix_fill_random(&mut a, 12345);
    matrix_fill_random(&mut b, 67890);
    matrix_multiply(&a, &b, &mut c, size);
    println!("Checksum: {:.9}", compute_checksum(&c));
}
