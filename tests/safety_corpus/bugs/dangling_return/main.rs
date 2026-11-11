// BUG: dangling reference returned from a function: a reference to a local.
#[allow(dead_code)]
struct Account {
    id: i64,
    balance: i64,
}

fn open_account(id: i64) -> &Account {
    let a = Account { id: id, balance: 100 };
    &a
}

fn main() {
    let a = open_account(7);
    let other = Account { id: 99, balance: 999999 };
    println!("id={} balance={} other={}", a.id, a.balance, other.id);
}
