// BUG: a struct keeps a reference to data that is released before the struct
// is used.
#[allow(dead_code)]
struct Report<'a> {
    title: i64,
    rows: &'a Vec<i64>,
}

impl<'a> Report<'a> {
    fn total(&self) -> i64 {
        let mut s = 0;
        let mut i = 0;
        while i < self.rows.len() {
            s += self.rows[i];
            i += 1;
        }
        s
    }
}

fn main() {
    let rows = vec![10, 20, 30];
    let report = Report { title: 1, rows: &rows };
    drop(rows);
    let scratch = vec![7000, 8000, 9000];
    println!("total={} scratch={}", report.total(), scratch.len());
}
