// BUG: data race: worker threads call a function that increments an
// unsynchronised global.
use std::thread;

static mut HITS: i64 = 0;

fn record(i: i64) -> i64 {
    HITS += 1;
    i
}

fn main() {
    thread::scope(|s| {
        for _ in 0..4 {
            s.spawn(|| {
                for i in 0..50000 {
                    record(i);
                }
            });
        }
    });
    println!("hits={}", HITS);
}
