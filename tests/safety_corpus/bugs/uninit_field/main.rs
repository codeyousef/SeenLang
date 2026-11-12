// BUG: uninitialised field: the object is constructed without `timeout_ms`
// and the field is then read.
struct Config {
    retries: i64,
    timeout_ms: i64,
}

fn main() {
    let c = Config { retries: 3 };
    println!("retries={} timeoutMs={}", c.retries, c.timeout_ms);
}
