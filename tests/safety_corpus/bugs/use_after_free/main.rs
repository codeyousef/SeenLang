// BUG: use-after-free. `a` is freed, then its field is read.
#[allow(dead_code)]
struct Account {
    id: i64,
    balance: i64,
}

fn main() {
    let a = Box::new(Account { id: 7, balance: 100 });
    let b = Box::new(Account { id: 8, balance: 200 });
    drop(a);
    let c = Box::new(Account { id: 9, balance: 900 });
    println!("balance={} others={}", a.balance, b.balance + c.balance);
}
