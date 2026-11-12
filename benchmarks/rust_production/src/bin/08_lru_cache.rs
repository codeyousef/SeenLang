// LRU Cache Benchmark
// Port of the Seen reference benchmarks/production/08_lru_cache.seen.
// Key -> node index uses Rust's standard-library hash map,
// std::collections::HashMap<i64, i64> with its default hasher (SipHash 1-3
// via RandomState), pre-sized with HashMap::with_capacity(capacity * 2) like
// Seen's HashMap<Int, Int>(capacity * 2). The doubly-linked list is the same
// parallel-array design as Seen (keys/values/prev/next as Vec<i64>, -1 as the
// null link, free list).
// Parameters: n = 10,000,000 operations, capacity = 100,000, 70% get / 30%
// put by i % 10; 31-bit LCG (seed 42, mod 2^31), key = rng % 200003.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: head/tail are plain i64 variables passed by &mut
// (Seen uses 1-element arrays to get pass-by-reference); Seen's write-only
// `size` counter is omitted.

use std::collections::HashMap;

fn move_to_front(
    node_idx: i64,
    prev: &mut [i64],
    next: &mut [i64],
    head: &mut i64,
    tail: &mut i64,
) {
    if node_idx == *head {
        return;
    }
    // Unlink from current position
    let p = prev[node_idx as usize];
    let nx = next[node_idx as usize];
    if p >= 0 {
        next[p as usize] = nx;
    }
    if nx >= 0 {
        prev[nx as usize] = p;
    }
    if node_idx == *tail {
        *tail = p;
    }
    // Link at front
    prev[node_idx as usize] = -1;
    next[node_idx as usize] = *head;
    let h = *head;
    if h >= 0 {
        prev[h as usize] = node_idx;
    }
    *head = node_idx;
}

fn benchmark_lru(n: i64, capacity: usize) -> i64 {
    let mut map: HashMap<i64, i64> = HashMap::with_capacity(capacity * 2);

    // Parallel arrays for the doubly-linked list nodes
    let mut keys: Vec<i64> = vec![0; capacity];
    let mut values: Vec<i64> = vec![0; capacity];
    let mut prev: Vec<i64> = vec![-1; capacity];
    let mut next: Vec<i64> = vec![-1; capacity];

    // Free list: initially all indices are free
    let mut free_list: Vec<i64> = vec![0; capacity];
    let mut free_count = capacity;
    for fi in 0..capacity {
        free_list[fi] = fi as i64;
    }

    let mut head: i64 = -1;
    let mut tail: i64 = -1;
    let mut checksum: i64 = 0;

    // LCG (31-bit state, never overflows 64 bits); keys fall in [0, key_space)
    // with key_space ~ 2x capacity so that gets hit and puts evict.
    let key_space: i64 = 200003;
    let mut rng: i64 = 42;

    for i in 0..n {
        rng = (rng * 1103515245 + 12345) % 2147483648;
        let key = rng % key_space;

        // 70% get, 30% put based on i % 10
        let rem2 = i - (i / 10) * 10;

        if rem2 < 7 {
            // GET operation
            let node_idx = map.get(&key).copied().unwrap_or(-1);
            if node_idx >= 0 {
                checksum += values[node_idx as usize];
                move_to_front(node_idx, &mut prev, &mut next, &mut head, &mut tail);
            }
        } else {
            // PUT operation
            let exist_idx = map.get(&key).copied().unwrap_or(-1);
            if exist_idx >= 0 {
                // Update existing
                values[exist_idx as usize] = key * 2;
                move_to_front(exist_idx, &mut prev, &mut next, &mut head, &mut tail);
            } else {
                // Insert new
                let node_idx;
                if free_count > 0 {
                    free_count -= 1;
                    node_idx = free_list[free_count];
                } else {
                    // Evict LRU (tail)
                    node_idx = tail;
                    let old_key = keys[node_idx as usize];
                    map.remove(&old_key);

                    let p = prev[node_idx as usize];
                    tail = p;
                    if p >= 0 {
                        next[p as usize] = -1;
                    } else {
                        head = -1;
                    }
                }

                keys[node_idx as usize] = key;
                values[node_idx as usize] = key * 2;
                prev[node_idx as usize] = -1;
                let h = head;
                next[node_idx as usize] = h;
                if h >= 0 {
                    prev[h as usize] = node_idx;
                }
                head = node_idx;
                if tail < 0 {
                    tail = node_idx;
                }
                map.insert(key, node_idx);
            }
        }
    }

    checksum
}

fn main() {
    let n: i64 = 10_000_000;
    let capacity: usize = 100_000;
    println!("Checksum: {}", benchmark_lru(n, capacity));
}
