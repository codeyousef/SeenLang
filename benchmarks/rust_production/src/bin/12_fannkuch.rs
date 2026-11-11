// Fannkuch-Redux Benchmark
// Port of the Seen reference benchmarks/production/12_fannkuch.seen.
// Parameters: N = 11. The permutation arrays (perm, perm1, count) hold 64-bit
// integers (Vec<i64>, Seen's native Int). Prints `Max flips: N` and then
// `Checksum: checksum * 1000 + max_flips`.
// Protocol: the workload runs exactly once; the external runner measures
// process wall time and peak RSS.
// Differences from Seen: results are returned as a tuple instead of through a
// 2-element out array.

fn run_fannkuch(n: usize) -> (i64, i64) {
    let mut perm: Vec<i64> = vec![0; n];
    let mut perm1: Vec<i64> = vec![0; n];
    let mut count: Vec<i64> = vec![0; n];

    for idx in 0..n {
        perm1[idx] = idx as i64;
    }

    let mut max_flips: i64 = 0;
    let mut checksum: i64 = 0;
    let mut perm_count: i64 = 0;
    let mut r = n;

    loop {
        // Decrement r, setting count[r-1] = r
        while r != 1 {
            count[r - 1] = r as i64;
            r -= 1;
        }

        // Copy perm1 to perm
        for ci in 0..n {
            perm[ci] = perm1[ci];
        }

        // Count flips
        let mut flips: i64 = 0;
        let mut k = perm[0];
        while k != 0 {
            // Reverse perm[0..=k]
            let mut lo = 0;
            let mut hi = k as usize;
            while lo < hi {
                perm.swap(lo, hi);
                lo += 1;
                hi -= 1;
            }
            flips += 1;
            k = perm[0];
        }

        if flips > max_flips {
            max_flips = flips;
        }

        if perm_count % 2 == 0 {
            checksum += flips;
        } else {
            checksum -= flips;
        }

        perm_count += 1;

        // Generate next permutation
        r = 1;
        loop {
            if r >= n {
                // All permutations done
                return (checksum, max_flips);
            }

            let perm0 = perm1[0];
            for pi in 0..r {
                perm1[pi] = perm1[pi + 1];
            }
            perm1[r] = perm0;

            count[r] -= 1;
            if count[r] > 0 {
                break;
            }
            r += 1;
        }
    }
}

fn main() {
    let n = 11;
    let (checksum, max_flips) = run_fannkuch(n);
    println!("Max flips: {}", max_flips);
    println!("Checksum: {}", checksum * 1000 + max_flips);
}
