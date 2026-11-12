// BUG: use after move. `close` takes ownership of the account; the caller
// then reads it.
#[allow(dead_code)]
struct Account {
    id: i64,
    balance: i64,
}

fn close(acct: Account) -> i64 {
    acct.balance
}

fn main() {
    let a = Account { id: 7, balance: 100 };
    let paid = close(a);
    let next = Account { id: 8, balance: 5 };
    println!("paid={} balance={} next={}", paid, a.balance, next.id);
}
