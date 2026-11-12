// BUG: integer overflow: a 64-bit accumulator exceeds its range.
fn accumulate(steps: usize) -> i64 {
    let mut total: i64 = 0;
    let mut i = 0;
    while i < steps {
        total = total + 1000000000000000000;
        i += 1;
    }
    total
}

fn main() {
    let mut steps = Vec::new();
    let mut i = 0;
    while i < 10 {
        steps.push(i);
        i += 1;
    }
    println!("total={}", accumulate(steps.len()));
}
