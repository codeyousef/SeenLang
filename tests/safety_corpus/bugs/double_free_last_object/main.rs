// BUG: double free of the only live heap object in the process.
#[allow(dead_code)]
struct Account {
    id: i64,
    balance: i64,
}

fn main() {
    let a = Box::new(Account { id: 7, balance: 100 });
    drop(a);
    drop(a);
    println!("done");
}
