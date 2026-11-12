// BUG: use after move on one branch: the token is consumed only when the
// condition holds, then read unconditionally.
struct Token {
    id: i64,
}

fn consume(t: Token) -> i64 {
    t.id
}

fn main() {
    let t = Token { id: 7 };
    let work = vec![1];
    let mut total = 0;
    if work.len() > 0 {
        total += consume(t);
    }
    println!("total={} id={}", total, t.id);
}
