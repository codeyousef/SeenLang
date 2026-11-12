// BUG: leak: a buffer is allocated on every iteration and never released.
// NOBUG: Rust drops `buf` at the end of each iteration; the forgotten free cannot be written in natural safe Rust.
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
    let mut checksum = 0;
    let mut round = 0;
    while round < 2000 {
        let buf = fill(256);
        checksum += buf[(round % 256) as usize];
        round += 1;
    }
    println!("checksum={}", checksum);
}
