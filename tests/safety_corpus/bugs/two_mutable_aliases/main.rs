// BUG: two mutable aliases: the same vector is passed as both the
// destination and the source of a function that mutates both.

// Appends every element of src, doubled, to dst, then empties src.
fn drain_doubled(dst: &mut Vec<i64>, src: &mut Vec<i64>) -> usize {
    let n = src.len();
    let mut i = 0;
    while i < n {
        dst.push(src[i] * 2);
        i += 1;
    }
    src.clear();
    n
}

fn fill(n: i64) -> Vec<i64> {
    let mut values = Vec::new();
    let mut i = 0;
    while i < n {
        values.push(i + 1);
        i += 1;
    }
    values
}

fn main() {
    let mut values = fill(3);
    let moved = drain_doubled(&mut values, &mut values);
    let mut sum = 0;
    for v in &values {
        sum += v;
    }
    println!("moved={} len={} sum={}", moved, values.len(), sum);
}
