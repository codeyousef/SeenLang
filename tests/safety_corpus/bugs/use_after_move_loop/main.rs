// BUG: use after move in a loop: the same token is consumed on every
// iteration.
struct Token {
    id: i64,
}

fn consume(t: Token) -> i64 {
    t.id
}

fn main() {
    let t = Token { id: 7 };
    let mut total = 0;
    let mut i = 0;
    while i < 3 {
        total += consume(t);
        i += 1;
    }
    println!("total={}", total);
}
