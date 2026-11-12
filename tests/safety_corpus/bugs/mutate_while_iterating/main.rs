// BUG: mutation while iterating: elements are removed from the vector that
// the for loop is walking.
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
    let mut values = fill(8);
    let mut seen = 0;
    let mut sum = 0;
    for v in &values {
        seen += 1;
        sum += v;
        if v % 2 == 1 {
            values.pop();
        }
    }
    println!("seen={} sum={} len={}", seen, sum, values.len());
}
