// rss_return (Rust) - is memory returned to the OS after a large structure is freed?
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * record RSS (rss_before_kb);
//   * allocate N = 4,000,000 small heap nodes (4 x 64-bit fields, 32 bytes each),
//     held in an array of pointers; record RSS (rss_peak_kb);
//   * fold a checksum over all nodes;
//   * free every node in index order, then the array; record RSS
//     (rss_after_free_kb). rss_retained_kb = rss_after_free_kb - rss_before_kb.
// No malloc_trim or allocator tuning is used: this is each language's default
// behaviour. RSS is read without allocating, so the measurement itself cannot
// change what the allocator does.
//
// Rust facilities used: Box<Node> per node (default global allocator = system
// malloc), held in Vec<Box<Node>> (Vec::with_capacity); released by drop.
// RSS is read from /proc/self/statm (no heap allocation).

struct Node {
    a: i64,
    b: i64,
    c: i64,
    d: i64,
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
    const N: i64 = 4_000_000;
    const MODULUS: i64 = 1_000_000_007;

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    drop(std::hint::black_box(Box::new(0i64)));

    let before = rss_kb();
    println!("Metric rss_before_kb: {}", before);

    let mut rng: i64 = 42;
    let mut nodes: Vec<Box<Node>> = Vec::with_capacity(N as usize);
    for i in 0..N {
        rng = (rng * 48271) % 2147483647;
        nodes.push(Box::new(Node { a: i, b: rng, c: rng % 1000, d: i * 2 }));
    }
    println!("Metric rss_peak_kb: {}", rss_kb());

    let mut checksum: i64 = 0;
    for node in nodes.iter() {
        checksum = (checksum * 31 + node.a + node.b % 1000 + node.c + node.d) % MODULUS;
    }

    // Vec drops its boxes in index order, then its own buffer.
    drop(nodes);
    let after = rss_kb();
    println!("Metric rss_after_free_kb: {}", after);
    println!("Metric rss_retained_kb: {}", after - before);
    println!("Checksum: {}", checksum);
}
