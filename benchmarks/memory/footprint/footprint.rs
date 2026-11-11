// footprint (Rust) - resident memory of three common data structures.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions); each phase
// builds the structure, reports RSS, folds a checksum over it, frees it and
// reports RSS again before the next phase starts:
//   1. 10,000,000 records { i64, i64, f64 } in an array;
//   2. a 1,000,000-entry hash map i64 -> i64;
//   3. 1,000,000 short strings "item-<i>" (6-11 bytes) in an array.
// "*_delta_kb" is RSS after building minus RSS just before that phase.
// An optional argument (structs | hashmap | strings) runs a single phase in a
// fresh process, so that memory retained from an earlier phase cannot be
// reused by (and hide the cost of) a later one. Default: all three, in order.
//
// Rust facilities used:
//   1. Vec<Rec> (contiguous, 24 bytes/record), Vec::with_capacity;
//   2. std::collections::HashMap<i64, i64> with the default SipHash hasher,
//      HashMap::with_capacity;
//   3. Vec<String>, each built with format!("item-{}", i).
// Everything is released by drop. RSS is read from /proc/self/statm.

use std::collections::HashMap;

struct Rec {
    a: i64,
    b: i64,
    c: f64,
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

fn structs_phase(n: i64, modulus: i64) -> i64 {
    let base = rss_kb();
    let mut recs: Vec<Rec> = Vec::with_capacity(n as usize);
    for i in 0..n {
        recs.push(Rec { a: i, b: i * 3, c: (i % 1000) as f64 * 0.25 });
    }
    let built = rss_kb();
    println!("Metric rss_structs_kb: {}", built);
    println!("Metric rss_structs_delta_kb: {}", built - base);
    let mut sum: i64 = 0;
    for rec in recs.iter() {
        sum = (sum + rec.a + rec.b + (rec.c * 4.0) as i64) % modulus;
    }
    drop(recs);
    println!("Metric rss_after_structs_free_kb: {}", rss_kb());
    sum
}

fn hashmap_phase(n: i64, modulus: i64) -> i64 {
    let base = rss_kb();
    let mut map: HashMap<i64, i64> = HashMap::with_capacity(n as usize);
    for i in 0..n {
        map.insert((i * 2654435761) % 1099511627776, i);
    }
    let built = rss_kb();
    println!("Metric rss_hashmap_kb: {}", built);
    println!("Metric rss_hashmap_delta_kb: {}", built - base);
    let mut sum: i64 = 0;
    for i in 0..n {
        let v = *map.get(&((i * 2654435761) % 1099511627776)).unwrap_or(&-1);
        sum = (sum * 31 + v) % modulus;
    }
    drop(map);
    println!("Metric rss_after_hashmap_free_kb: {}", rss_kb());
    sum
}

fn strings_phase(n: i64, modulus: i64) -> i64 {
    let base = rss_kb();
    let mut strs: Vec<String> = Vec::with_capacity(n as usize);
    for i in 0..n {
        strs.push(format!("item-{}", i));
    }
    let built = rss_kb();
    println!("Metric rss_strings_kb: {}", built);
    println!("Metric rss_strings_delta_kb: {}", built - base);
    let mut sum: i64 = 0;
    for s in strs.iter() {
        let bytes = s.as_bytes();
        sum = (sum * 31 + bytes.len() as i64 + bytes[bytes.len() - 1] as i64) % modulus;
    }
    drop(strs);
    println!("Metric rss_after_strings_free_kb: {}", rss_kb());
    sum
}

fn main() {
    const MODULUS: i64 = 1_000_000_007;
    // Optional argument: structs | hashmap | strings (default: all three).
    let phase = std::env::args().nth(1).unwrap_or_else(|| "all".to_string());

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    drop(std::hint::black_box(Box::new(0i64)));

    println!("Metric rss_baseline_kb: {}", rss_kb());
    let (mut c1, mut c2, mut c3) = (0i64, 0i64, 0i64);
    if phase == "all" || phase == "structs" {
        c1 = structs_phase(10_000_000, MODULUS);
    }
    if phase == "all" || phase == "hashmap" {
        c2 = hashmap_phase(1_000_000, MODULUS);
    }
    if phase == "all" || phase == "strings" {
        c3 = strings_phase(1_000_000, MODULUS);
    }
    let checksum = ((c1 * 31 + c2) % MODULUS * 31 + c3) % MODULUS;
    println!("Checksum: {}", checksum);
}
