// BUG: uninitialised read: `total` is declared without a value and then
// accumulated into.
fn main() {
    let mut total: i64;
    let mut i = 0;
    while i < 4 {
        total = total + i;
        i += 1;
    }
    println!("total={}", total);
}
