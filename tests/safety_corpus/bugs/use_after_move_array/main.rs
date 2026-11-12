// BUG: use after move of an array: `sum_and_release` takes ownership of the
// vector; the caller then reads it.
fn sum_and_release(values: Vec<i64>) -> i64 {
    let mut s = 0;
    let mut i = 0;
    while i < values.len() {
        s += values[i];
        i += 1;
    }
    s
}

fn main() {
    let values = vec![1, 2, 3];
    let s = sum_and_release(values);
    let other = vec![111, 222, 333];
    println!("sum={} len={} first={} other={}", s, values.len(), values[0], other.len());
}
