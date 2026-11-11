// steady_state (Rust) - does RSS stay flat in a long-running bounded cache?
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * a cache of at most CAP = 100,000 entries: hash map key -> small heap
//     object (3 x 64-bit fields), plus a ring buffer of keys for FIFO eviction;
//   * ROUNDS = 50 rounds of PER_ROUND = 200,000 steps (10,000,000 in total).
//     Each step: if the cache is full, evict the oldest key (remove from the
//     map, fold and free its object); insert a new unique key with a freshly
//     allocated object; look up one pseudo-random live key and fold its value;
//   * RSS is sampled after every round: rss_round_NN_kb is printed for rounds
//     1, 5, 10, ..., 50 and rss_steady_min_kb / rss_steady_max_kb cover rounds
//     26..50 (the second half);
//   * finally every entry is removed and freed and the map is destroyed
//     (rss_after_free_kb).
//
// Rust facilities used: std::collections::HashMap<i64, Box<Entry>> with the
// default SipHash hasher (HashMap::with_capacity), Box per entry (system
// malloc), Vec<i64> ring; released by drop.
// RSS is read from /proc/self/statm (no heap allocation).

use std::collections::HashMap;

struct Entry {
    #[allow(dead_code)]
    key: i64,
    x: i64,
    y: i64,
}

// Resident set size in kB: second field of /proc/self/statm times 4 (4 kB
// pages). Reads into a stack buffer: no heap allocation, so measuring does
// not disturb the allocator state being measured.
fn rss_kb() -> i64 {
    use std::io::Read;
    let mut buf = [0u8; 256];
    let n = match std::fs::File::open("/proc/self/statm") {
        Ok(mut f) => f.read(&mut buf).unwrap_or(0),
        Err(_) => return -1,
    };
    let mut i = 0;
    while i < n && buf[i] != b' ' {
        i += 1;
    }
    i += 1;
    let mut pages: i64 = 0;
    while i < n && buf[i].is_ascii_digit() {
        pages = pages * 10 + (buf[i] - b'0') as i64;
        i += 1;
    }
    pages * 4
}

fn main() {
    const CAP: i64 = 100_000;
    const ROUNDS: i64 = 50;
    const PER_ROUND: i64 = 200_000;
    const MODULUS: i64 = 1_000_000_007;

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    drop(std::hint::black_box(Box::new(0i64)));

    println!("Metric rss_before_kb: {}", rss_kb());

    let mut map: HashMap<i64, Box<Entry>> = HashMap::with_capacity(CAP as usize);
    let mut ring: Vec<i64> = vec![0; CAP as usize];
    let mut head: usize = 0;
    let mut count: i64 = 0;
    let mut rng: i64 = 42;
    let mut checksum: i64 = 0;
    let mut g: i64 = 0;
    let mut steady_min: i64 = 0;
    let mut steady_max: i64 = 0;

    for round in 1..=ROUNDS {
        for _ in 0..PER_ROUND {
            rng = (rng * 48271) % 2147483647;
            let key = (g * 2654435761) % 1099511627776 + 1;
            if count == CAP {
                let old = map.remove(&ring[head]).unwrap();
                checksum = (checksum * 31 + old.x + old.y) % MODULUS;
                drop(old);
            } else {
                count += 1;
            }
            map.insert(key, Box::new(Entry { key, x: rng % 1000003, y: g % 1000 }));
            ring[head] = key;
            head += 1;
            if head == CAP as usize {
                head = 0;
            }
            let probe = ring[(rng % CAP) as usize];
            if probe != 0 {
                let hit = map.get(&probe).unwrap();
                checksum = (checksum + hit.x) % MODULUS;
            }
            g += 1;
        }
        let rss = rss_kb();
        if round == 1 || round % 5 == 0 {
            println!("Metric rss_round_{:02}_kb: {}", round, rss);
        }
        if round > ROUNDS / 2 {
            if steady_min == 0 || rss < steady_min {
                steady_min = rss;
            }
            if rss > steady_max {
                steady_max = rss;
            }
        }
    }
    println!("Metric rss_steady_min_kb: {}", steady_min);
    println!("Metric rss_steady_max_kb: {}", steady_max);

    for i in 0..CAP as usize {
        let key = ring[i];
        if key != 0 {
            let old = map.remove(&key).unwrap();
            checksum = (checksum * 31 + old.x + old.y) % MODULUS;
            drop(old);
        }
    }
    drop(map);
    drop(ring);
    println!("Metric rss_after_free_kb: {}", rss_kb());
    println!("Checksum: {}", checksum);
}
