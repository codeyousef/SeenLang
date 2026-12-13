// Port of the Seen reference benchmarks/production/18_lru_same_map.seen.
// LRU Cache Benchmark, same hash map in every language (18).
// The LRU logic, parameters and checksum are those of 08_lru_cache. The only
// difference: instead of each language's standard hash map (08), every
// language runs the same hand-written open-addressing table, so this benchmark
// compares the languages on identical code rather than their libraries:
//   * 2^18 = 262,144 slots (keys and values in two Int arrays), EMPTY = -1,
//     never resized (at most 100,000 live keys, load factor <= 0.39);
//   * home slot = ((key * 2654435761) >> 12) & (2^18 - 1); keys are below
//     200,003, so the product stays below 2^50 (no overflow in any language);
//   * linear probing; removal by backward shift (no tombstones).
// Rust: Vec<i64> tables with ordinary checked indexing. Protocol: the workload
// runs exactly once and prints one `Checksum:` line. Differences from Seen:
// head/tail are i64 variables passed by &mut (Seen uses 1-element arrays).

const MASK: usize = (1 << 18) - 1;
const EMPTY: i64 = -1;

fn map_home(key: i64) -> usize {
    ((key * 2654435761) >> 12) as usize & MASK
}

fn map_find(mkeys: &[i64], key: i64) -> i64 {
    let mut i = map_home(key);
    loop {
        let k = mkeys[i];
        if k == key {
            return i as i64;
        }
        if k == EMPTY {
            return -1;
        }
        i = (i + 1) & MASK;
    }
}

fn map_get(mkeys: &[i64], mvals: &[i64], key: i64) -> i64 {
    let i = map_find(mkeys, key);
    if i < 0 {
        return -1;
    }
    mvals[i as usize]
}

fn map_insert(mkeys: &mut [i64], mvals: &mut [i64], key: i64, value: i64) {
    let mut i = map_home(key);
    loop {
        let k = mkeys[i];
        if k == EMPTY || k == key {
            mkeys[i] = key;
            mvals[i] = value;
            return;
        }
        i = (i + 1) & MASK;
    }
}

// Backward-shift deletion: move later entries of the probe run into the
// hole unless their home slot lies cyclically in (hole, entry].
fn map_remove(mkeys: &mut [i64], mvals: &mut [i64], key: i64) {
    let found = map_find(mkeys, key);
    if found < 0 {
        return;
    }
    let mut i = found as usize;
    loop {
        let mut j = i;
        loop {
            j = (j + 1) & MASK;
            let kj = mkeys[j];
            if kj == EMPTY {
                mkeys[i] = EMPTY;
                return;
            }
            let h = map_home(kj);
            let stays = if i <= j { i < h && h <= j } else { i < h || h <= j };
            if !stays {
                break;
            }
        }
        mkeys[i] = mkeys[j];
        mvals[i] = mvals[j];
        i = j;
    }
}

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
    let mut mkeys: Vec<i64> = vec![EMPTY; MASK + 1];
    let mut mvals: Vec<i64> = vec![0; MASK + 1];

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
            let node_idx = map_get(&mkeys, &mvals, key);
            if node_idx >= 0 {
                checksum += values[node_idx as usize];
                move_to_front(node_idx, &mut prev, &mut next, &mut head, &mut tail);
            }
        } else {
            // PUT operation
            let exist_idx = map_get(&mkeys, &mvals, key);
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
                    map_remove(&mut mkeys, &mut mvals, old_key);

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
                map_insert(&mut mkeys, &mut mvals, key, node_idx);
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
