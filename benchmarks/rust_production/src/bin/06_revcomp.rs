// Reverse Complement Benchmark
// Port of the Seen reference benchmarks/production/06_revcomp.seen.
// Parameters: n = 5,000,000 bases (LCG seed 42), 50 ping-pong repetitions;
// each repetition allocates a fresh zero-filled result array, writes it by
// index, and frees the previous sequence. Sequences and the 256-entry
// complement table are Vec<i64> (Seen Array<Int>).
// checksum += next[r] * (r + 1) + next[n - 1 - r] per repetition, plus the sum
// of the final sequence.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: none.

fn create_complement_table() -> Vec<i64> {
    let mut table: Vec<i64> = vec![0; 256];
    for i in 0..256 {
        table[i] = i as i64;
    }

    table[65] = 84;
    table[67] = 71;
    table[71] = 67;
    table[84] = 65;
    table[85] = 65;
    table[77] = 75;
    table[82] = 89;
    table[87] = 87;
    table[83] = 83;
    table[89] = 82;
    table[75] = 77;
    table[86] = 66;
    table[72] = 68;
    table[68] = 72;
    table[66] = 86;
    table[78] = 78;

    table[97] = 116;
    table[99] = 103;
    table[103] = 99;
    table[116] = 97;
    table[117] = 97;
    table[109] = 107;
    table[114] = 121;
    table[119] = 119;
    table[115] = 115;
    table[121] = 114;
    table[107] = 109;
    table[118] = 98;
    table[104] = 100;
    table[100] = 104;
    table[98] = 118;
    table[110] = 110;

    table
}

fn reverse_complement(seq: &[i64], table: &[i64]) -> Vec<i64> {
    let len = seq.len();
    let mut result: Vec<i64> = vec![0; len];

    for i in 0..len {
        result[i] = table[seq[len - 1 - i] as usize];
    }

    result
}

fn generate_sequence(n: usize, seed: i64) -> Vec<i64> {
    let mut seq: Vec<i64> = vec![0; n];
    let bases: Vec<i64> = vec![65, 67, 71, 84];

    let mut current_seed = seed;
    for i in 0..n {
        current_seed = (current_seed * 1103515245 + 12345) % 2147483647;
        if current_seed < 0 {
            current_seed = -current_seed;
        }
        let idx = (current_seed % 4) as usize;
        seq[i] = bases[idx];
    }

    seq
}

fn compute_checksum(seq: &[i64]) -> i64 {
    let mut sum = 0;
    for &v in seq {
        sum += v;
    }
    sum
}

fn main() {
    let n: usize = 5_000_000;
    let reps: usize = 50;
    let table = create_complement_table();
    let mut cur = generate_sequence(n, 42);
    let mut checksum: i64 = 0;
    for r in 0..reps {
        let next = reverse_complement(&cur, &table);
        checksum += next[r] * (r as i64 + 1) + next[n - 1 - r];
        // Assignment drops (frees) the previous sequence, as Seen's cur.free().
        cur = next;
    }
    checksum += compute_checksum(&cur);
    println!("Checksum: {}", checksum);
}
