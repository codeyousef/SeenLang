// BUG: out-of-bounds read: the loop bound is off by one (<= instead of <).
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
    let values = fill(4);
    let mut sum = 0;
    let mut i = 0;
    while i <= values.len() {
        sum += values[i];
        i += 1;
    }
    println!("sum={}", sum);
}
