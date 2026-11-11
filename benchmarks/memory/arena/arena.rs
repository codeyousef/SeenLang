// arena (Rust) - arena / region (bump) allocation with bulk reset.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * ROUNDS = 200 rounds; in each round allocate PER_ROUND = 250,000 nodes of
//     32 bytes (id, val, w: f64, prev pointer) from one arena, linking every
//     node to the previously allocated one;
//   * walk the list from the last node back to the first, folding the fields
//     into the checksum;
//   * reset the arena (bulk free) and start the next round.
// 50,000,000 arena allocations in total; 8 MB live per round.
//
// Rust facilities used: the bumpalo crate (Bump::with_capacity(8 MiB),
// bump.alloc(Node), bump.reset()); nodes are linked with Option<&Node>.
// RSS is read from /proc/self/statm (no heap allocation).

use bumpalo::Bump;

struct Node<'a> {
    id: i64,
    val: i64,
    w: f64,
    prev: Option<&'a Node<'a>>,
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
    const ROUNDS: i64 = 200;
    const PER_ROUND: i64 = 250_000;
    const ARENA_BYTES: usize = 8_388_608;
    const MODULUS: i64 = 1_000_000_007;

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    drop(std::hint::black_box(Box::new(0i64)));

    println!("Metric rss_before_kb: {}", rss_kb());

    let mut bump = Bump::with_capacity(ARENA_BYTES);
    let mut rng: i64 = 42;
    let mut checksum: i64 = 0;
    for round in 0..ROUNDS {
        {
            let mut prev: Option<&Node> = None;
            for k in 0..PER_ROUND {
                rng = (rng * 48271) % 2147483647;
                let node: &Node = bump.alloc(Node { id: k, val: rng, w: (rng % 1000) as f64 * 0.5, prev });
                prev = Some(node);
            }
            let mut cur = prev;
            while let Some(node) = cur {
                checksum = (checksum * 31 + node.id + node.val % 1000 + (node.w * 2.0) as i64) % MODULUS;
                cur = node.prev;
            }
        }
        if round == ROUNDS - 1 {
            println!("Metric rss_arena_kb: {}", rss_kb());
        }
        bump.reset();
    }
    drop(bump);
    println!("Metric rss_after_free_kb: {}", rss_kb());
    println!("Checksum: {}", checksum);
}
