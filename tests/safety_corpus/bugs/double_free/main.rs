// BUG: double free. `a` is released twice while other objects are live.
#[allow(dead_code)]
struct Account {
    id: i64,
    balance: i64,
}

fn main() {
    let keep = Box::new(Account { id: 1, balance: 10 });
    let a = Box::new(Account { id: 7, balance: 100 });
    println!("closing {}", a.id);
    drop(a);
    drop(a);
    let x = Box::new(Account { id: 2, balance: 20 });
    let mut y = Box::new(Account { id: 3, balance: 30 });
    y.balance = 5000;
    println!("x.id={} x.balance={} y.id={} keep={}", x.id, x.balance, y.id, keep.balance);
}
