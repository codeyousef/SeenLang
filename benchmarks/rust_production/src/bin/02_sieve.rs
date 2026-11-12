// Sieve of Eratosthenes Benchmark
// Port of the Seen reference benchmarks/production/02_sieve.seen.
// Parameters: limit = 10,000,000, 10 repetitions. Flags are 64-bit integers
// (Vec<i64>, matching Seen's Array<Int>); primes are pushed to a growable
// Vec<i64> that starts empty; both arrays are freed every repetition.
// checksum += prime count + prime sum per repetition.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none.

fn sieve_of_eratosthenes(limit: usize) -> Vec<i64> {
    let mut is_prime: Vec<i64> = vec![1; limit + 1];

    is_prime[0] = 0;
    is_prime[1] = 0;

    let mut p = 2;
    while p * p <= limit {
        if is_prime[p] != 0 {
            let mut j = p * p;
            while j <= limit {
                is_prime[j] = 0;
                j += p;
            }
        }
        p += 1;
    }

    let mut primes: Vec<i64> = Vec::new();
    for idx in 2..=limit {
        if is_prime[idx] != 0 {
            primes.push(idx as i64);
        }
    }

    primes
    // is_prime is freed here (Seen: is_prime.free())
}

fn compute_checksum(primes: &[i64]) -> i64 {
    let mut sum = 0;
    for &p in primes {
        sum += p;
    }
    sum
}

fn main() {
    let limit = 10_000_000;
    let reps = 10;
    let mut checksum: i64 = 0;
    for _ in 0..reps {
        let primes = sieve_of_eratosthenes(limit);
        checksum += primes.len() as i64 + compute_checksum(&primes);
        // primes is freed at the end of each repetition (Seen: primes.free())
    }
    println!("Checksum: {}", checksum);
}
