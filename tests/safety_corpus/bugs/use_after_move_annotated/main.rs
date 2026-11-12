// BUG: use after move (Seen side uses a @move class; every Rust struct moves).
struct Token {
    id: i64,
}

fn consume(t: Token) -> i64 {
    t.id
}

fn main() {
    let t = Token { id: 7 };
    let first = consume(t);
    println!("first={} again={}", first, t.id);
}
