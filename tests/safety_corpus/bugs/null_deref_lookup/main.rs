// BUG: null dereference: a lookup that finds nothing returns None and the
// caller uses the result without checking.
struct User {
    id: i64,
    score: i64,
}

fn lookup(users: &Vec<User>, id: i64) -> Option<&User> {
    let mut i = 0;
    while i < users.len() {
        let u = &users[i];
        if u.id == id {
            return Some(u);
        }
        i += 1;
    }
    None
}

fn seed() -> Vec<User> {
    vec![User { id: 1, score: 10 }, User { id: 2, score: 20 }]
}

fn main() {
    let users = seed();
    let hit = lookup(&users, 2).unwrap();
    let miss = lookup(&users, 3).unwrap();
    println!("hit={} miss={}", hit.score, miss.score);
}
