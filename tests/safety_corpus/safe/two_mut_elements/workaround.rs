// SAFE (workaround): split the slice so the two elements live in disjoint
// halves before borrowing them mutably.
struct Account {
    id: i64,
    balance: i64,
}

fn transfer(from: &mut Account, to: &mut Account, amount: i64) -> bool {
    if from.balance < amount {
        return false;
    }
    from.balance -= amount;
    to.balance += amount;
    true
}

fn pair_mut(accounts: &mut [Account], a: usize, b: usize) -> (&mut Account, &mut Account) {
    if a < b {
        let (left, right) = accounts.split_at_mut(b);
        (&mut left[a], &mut right[0])
    } else {
        let (left, right) = accounts.split_at_mut(a);
        (&mut right[0], &mut left[b])
    }
}

fn main() {
    let mut accounts: Vec<Account> = Vec::new();
    for i in 0..5 {
        accounts.push(Account { id: i, balance: 100 * (i + 1) });
    }
    let mut ok = 0;
    for round in 0..20usize {
        let a = round % 5;
        let b = (round * 2 + 1) % 5;
        if a != b {
            let (from, to) = pair_mut(&mut accounts, a, b);
            if transfer(from, to, 35 + round as i64 * 7) {
                ok += 1;
            }
        }
    }
    let mut total = 0;
    for acct in &accounts {
        total += acct.balance * (acct.id + 1);
    }
    println!("checksum={}", total * 100 + ok);
}
