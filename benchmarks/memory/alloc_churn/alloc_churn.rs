// alloc_churn (Rust) - allocation churn of many small heap objects.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * a table of SLOTS = 100,000 live heap objects (4 fields, 32 bytes);
//   * STEPS = 20,000,000 times: pick a pseudo-random slot (MINSTD LCG), fold
//     the old object's fields into the checksum, free it, allocate a
//     replacement;
//   * finally fold and free every live object.
//
// Rust facilities used: `Box<Node>` per object (default global allocator =
// system malloc), table is `Vec<Option<Box<Node>>>` so the old box is dropped
// before the replacement is allocated, exactly like the other languages.
// RSS is read from /proc/self/statm (no heap allocation).

struct Node {
    id: i64,
    a: i64,
    b: i64,
    w: f64,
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
    const SLOTS: i64 = 100_000;
    const STEPS: i64 = 20_000_000;
    const MODULUS: i64 = 1_000_000_007;

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    drop(std::hint::black_box(Box::new(0i64)));

    println!("Metric rss_before_kb: {}", rss_kb());

    let mut rng: i64 = 42;
    let mut checksum: i64 = 0;
    let mut table: Vec<Option<Box<Node>>> = Vec::with_capacity(SLOTS as usize);
    for i in 0..SLOTS {
        rng = (rng * 48271) % 2147483647;
        table.push(Some(Box::new(Node { id: i, a: rng, b: 0, w: (rng % 1000) as f64 * 0.5 })));
    }
    println!("Metric rss_live_kb: {}", rss_kb());

    for step in 0..STEPS {
        rng = (rng * 48271) % 2147483647;
        let slot = (rng % SLOTS) as usize;
        let old = table[slot].take().unwrap();
        checksum = (checksum * 31 + old.id + old.a % 1000 + old.b + (old.w * 2.0) as i64) % MODULUS;
        let nb = old.b + 1;
        drop(old);
        table[slot] = Some(Box::new(Node { id: step, a: rng, b: nb, w: (rng % 1000) as f64 * 0.5 }));
    }
    println!("Metric rss_end_kb: {}", rss_kb());

    for slot in table.iter_mut() {
        let node = slot.take().unwrap();
        checksum = (checksum * 31 + node.id + node.b) % MODULUS;
        drop(node);
    }
    drop(table);
    println!("Metric rss_after_free_kb: {}", rss_kb());
    println!("Checksum: {}", checksum);
}
