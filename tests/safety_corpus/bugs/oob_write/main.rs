// BUG: out-of-bounds write: the loop bound is off by one (<= instead of <).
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
    let mut values = fill(4);
    let guard = fill(4);
    let mut i = 0;
    while i <= values.len() {
        values[i] = 0;
        i += 1;
    }
    println!("len={} guard0={}", values.len(), guard[0]);
}
