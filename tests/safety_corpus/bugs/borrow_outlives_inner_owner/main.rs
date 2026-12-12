// BUG: a reference declared outside a block points at an element owned by the
// block and is read after the block drops its owner.
#[allow(dead_code)]
struct Account {
    id: i64,
    balance: i64,
}

fn open_accounts(base: i64) -> Vec<Account> {
    vec![
        Account { id: base, balance: 100 },
        Account { id: base + 1, balance: 200 },
    ]
}

fn main() {
    let saved = open_accounts(1);
    let mut best = &saved[0];
    if !saved.is_empty() {
        let fresh = open_accounts(7);
        best = &fresh[1];
    }
    let scratch = open_accounts(99);
    println!("id={} balance={} scratch={}", best.id, best.balance, scratch.len());
}
