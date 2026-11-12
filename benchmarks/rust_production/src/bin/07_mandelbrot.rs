// Mandelbrot Set Benchmark
// Port of the Seen reference benchmarks/production/07_mandelbrot.seen.
// Parameters: 4096 x 4096 pixels (a power of two, so the pixel coordinates are exact and the
// checksum cannot depend on whether a compiler fuses multiply-add), max_iter = 100, region [-2.5, 1] x [-1, 1].
// The iteration counts are accumulated inline into the checksum; no pixel
// array is allocated.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none.

fn mandelbrot_pixel(cx: f64, cy: f64, max_iter: i64) -> i64 {
    let mut zx = 0.0;
    let mut zy = 0.0;
    let mut iteration = 0;

    while iteration < max_iter {
        let zx2: f64 = zx * zx;
        let zy2: f64 = zy * zy;

        if zx2 + zy2 > 4.0 {
            return iteration;
        }

        let new_zy: f64 = 2.0 * zx * zy + cy;
        zx = zx2 - zy2 + cx;
        zy = new_zy;

        iteration += 1;
    }

    iteration
}

fn compute_mandelbrot(width: i64, height: i64, max_iter: i64) -> i64 {
    let mut checksum = 0;

    let x_min: f64 = -2.5;
    let x_max: f64 = 1.0;
    let y_min: f64 = -1.0;
    let y_max: f64 = 1.0;

    let x_scale: f64 = (x_max - x_min) / width as f64;
    let y_scale: f64 = (y_max - y_min) / height as f64;

    for y in 0..height {
        for x in 0..width {
            let cx: f64 = x_min + (x as f64) * x_scale;
            let cy: f64 = y_min + (y as f64) * y_scale;

            let iter = mandelbrot_pixel(cx, cy, max_iter);
            checksum += iter;
        }
    }

    checksum
}

fn main() {
    let width: i64 = 4096;
    let height: i64 = 4096;
    let max_iter: i64 = 100;
    println!("Checksum: {}", compute_mandelbrot(width, height, max_iter));
}
