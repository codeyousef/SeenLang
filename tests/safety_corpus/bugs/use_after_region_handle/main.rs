// BUG: use of a value after its region/scope ended: a reference into a
// scoped allocation is used after the scope closed.
fn main() {
    let stale: &i64;
    let inside;
    {
        let region = vec![42i64; 8];
        let slot = &region[0];
        inside = *slot;
        stale = slot;
    }
    println!("inside={} after={}", inside, *stale);
}
