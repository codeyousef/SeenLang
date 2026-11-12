// BUG: iterator invalidation: pushing onto the vector inside the for loop
// that iterates it (the backing storage is reallocated mid-iteration).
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
    let mut seen = 0;
    let mut sum = 0;
    for v in &values {
        seen += 1;
        sum += v;
        let mut k = 0;
        while k < 64 {
            values.push(v * 1000 + k);
            k += 1;
        }
    }
    println!("seen={} sum={} len={}", seen, sum, values.len());
}
