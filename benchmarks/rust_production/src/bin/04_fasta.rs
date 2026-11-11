// FASTA Generation Benchmark
// Port of the Seen reference benchmarks/production/04_fasta.seen.
// Parameters: n = 5,000,000 -> repeat sequence of 2n, IUB random sequence of
// 3n, Homo sapiens random sequence of 5n; LCG seed 42 (3877 / 29573 / 139968)
// shared across both random sequences. Sequences are Vec<i64> (Seen
// Array<Int>), allocated zero-filled at full length and written by index;
// frequency tables are parallel arrays with an early-break linear search.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none.

struct Random {
    seed: i64,
}

impl Random {
    fn new(seed: i64) -> Random {
        Random { seed }
    }

    fn next(&mut self) -> f64 {
        self.seed = (self.seed * 3877 + 29573) % 139968;
        self.seed as f64 / 139968.0
    }
}

fn make_cumulative(freq_probs: &mut [f64], count: usize) {
    let mut cumulative = 0.0;
    for i in 0..count {
        cumulative += freq_probs[i];
        freq_probs[i] = cumulative;
    }
}

fn repeat_fasta(s: &[i64], n: usize) -> Vec<i64> {
    let mut result: Vec<i64> = vec![0; n];
    let len = s.len();
    for i in 0..n {
        result[i] = s[i % len];
    }
    result
}

fn random_fasta(
    freq_chars: &[i64],
    freq_probs: &[f64],
    num_freqs: usize,
    n: usize,
    rng: &mut Random,
) -> Vec<i64> {
    let mut result: Vec<i64> = vec![0; n];
    for i in 0..n {
        let r = rng.next();
        // Early-break search: stop scanning as soon as we find the match
        let mut si = 0;
        while si < num_freqs {
            if r < freq_probs[si] {
                result[i] = freq_chars[si];
                break;
            }
            si += 1;
        }
        if si == num_freqs {
            result[i] = freq_chars[num_freqs - 1];
        }
    }
    result
}

fn compute_checksum(data: &[i64]) -> i64 {
    let mut sum = 0;
    for &v in data {
        sum += v;
    }
    sum
}

fn main() {
    let n: usize = 5_000_000;

    let alu_str = b"GGCCGGGCGCGGTGGCTCACGCCTGTAATCCCAGCACTTTGGGAGGCCGAGGCGGGCGGATCACCTGAGGTCAGGAGTTCGAGACCAGCCTGGCCAACATGGTGAAACCCCGTCTCTACTAAAAATACAAAAATTAGCCGGGCGTGGTGGCGCGCGCCTGTAATCCCAGCTACTCGGGAGGCTGAGGCAGGAGAATCGCTTGAACCCGGGAGGCGGAGGTTGCAGTGAGCCGAGATCGCGCCACTGCACTCCAGCCTGGGCGACAGAGCGAGACTCCGTCTCAAAAA";
    let mut alu: Vec<i64> = Vec::new();
    for ai in 0..287 {
        alu.push(alu_str[ai] as i64);
    }

    // Homo sapiens frequency table (4 entries)
    let hs_chars: Vec<i64> = vec![97, 99, 103, 116];
    let mut hs_probs: Vec<f64> = vec![
        0.3029549426680,
        0.1979883004921,
        0.1975473066391,
        0.3015094502008,
    ];
    make_cumulative(&mut hs_probs, 4);

    // IUB frequency table (15 entries)
    let iub_chars: Vec<i64> = vec![97, 99, 103, 116, 66, 68, 72, 75, 77, 78, 82, 83, 86, 87, 89];
    let mut iub_probs: Vec<f64> = vec![
        0.27, 0.12, 0.12, 0.27, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02,
    ];
    make_cumulative(&mut iub_probs, 15);

    let mut rng = Random::new(42);
    let seq1 = repeat_fasta(&alu, n * 2);
    let seq2 = random_fasta(&iub_chars, &iub_probs, 15, n * 3, &mut rng);
    let seq3 = random_fasta(&hs_chars, &hs_probs, 4, n * 5, &mut rng);
    let checksum = compute_checksum(&seq1) + compute_checksum(&seq2) + compute_checksum(&seq3);
    println!("Checksum: {}", checksum);
}
