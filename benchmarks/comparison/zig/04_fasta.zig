// FASTA Generation Benchmark -- Zig port of the Seen reference
// benchmarks/production/04_fasta.seen.
//
// Parameters: n = 5,000,000; ALU repeat of 2n, IUB random of 3n, Homo sapiens
// random of 5n, one shared LCG (seed 42, *3877 +29573 mod 139968).
// Sequences are contiguous arrays of 64-bit integers (Seen's Array<Int>), the
// frequency tables are parallel arrays (i64 codes / f64 cumulative
// probabilities), and all three sequences stay alive until the checksum
// (sum of all elements) is computed.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: memory comes from std.heap.c_allocator (libc malloc);
// the small frequency tables are stack arrays rather than heap arrays; the
// sequences are freed at scope exit (Seen leaves them to process exit);
// output goes through libc printf.
const std = @import("std");

const allocator = std.heap.c_allocator;

const Random = struct {
    seed: i64,

    fn next(self: *Random) f64 {
        self.seed = @rem(self.seed * 3877 + 29573, 139968);
        return @as(f64, @floatFromInt(self.seed)) / 139968.0;
    }
};

fn makeCumulative(freq_probs: []f64) void {
    var cumulative: f64 = 0.0;
    for (freq_probs) |*p| {
        cumulative += p.*;
        p.* = cumulative;
    }
}

fn repeatFasta(s: []const i64, n: usize) ![]i64 {
    const result = try allocator.alloc(i64, n);
    @memset(result, 0);
    const len = s.len;
    for (0..n) |i| {
        result[i] = s[i % len];
    }
    return result;
}

fn randomFasta(freq_chars: []const i64, freq_probs: []const f64, n: usize, rng: *Random) ![]i64 {
    const result = try allocator.alloc(i64, n);
    @memset(result, 0);
    const num_freqs = freq_probs.len;
    for (0..n) |i| {
        const r = rng.next();
        // Early-break search: stop scanning as soon as the match is found.
        var si: usize = 0;
        while (si < num_freqs) : (si += 1) {
            if (r < freq_probs[si]) {
                result[i] = freq_chars[si];
                break;
            }
        }
        if (si == num_freqs) {
            result[i] = freq_chars[num_freqs - 1];
        }
    }
    return result;
}

fn computeChecksum(data: []const i64) i64 {
    var sum: i64 = 0;
    for (data) |v| sum += v;
    return sum;
}

const alu_str = "GGCCGGGCGCGGTGGCTCACGCCTGTAATCCCAGCACTTTGGGAGGCCGAGGCGGGCGGATCACCTGAGGTCAGGAGTTCGAGACCAGCCTGGCCAACATGGTGAAACCCCGTCTCTACTAAAAATACAAAAATTAGCCGGGCGTGGTGGCGCGCGCCTGTAATCCCAGCTACTCGGGAGGCTGAGGCAGGAGAATCGCTTGAACCCGGGAGGCGGAGGTTGCAGTGAGCCGAGATCGCGCCACTGCACTCCAGCCTGGGCGACAGAGCGAGACTCCGTCTCAAAAA";

pub fn main() !void {
    const n: usize = 5_000_000;

    var alu: std.ArrayList(i64) = .empty;
    defer alu.deinit(allocator);
    for (alu_str[0..287]) |ch| {
        try alu.append(allocator, ch);
    }

    // Homo sapiens frequency table (4 entries)
    const hs_chars = [4]i64{ 'a', 'c', 'g', 't' };
    var hs_probs = [4]f64{ 0.3029549426680, 0.1979883004921, 0.1975473066391, 0.3015094502008 };
    makeCumulative(&hs_probs);

    // IUB frequency table (15 entries)
    const iub_chars = [15]i64{ 'a', 'c', 'g', 't', 'B', 'D', 'H', 'K', 'M', 'N', 'R', 'S', 'V', 'W', 'Y' };
    var iub_probs = [15]f64{ 0.27, 0.12, 0.12, 0.27, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02, 0.02 };
    makeCumulative(&iub_probs);

    var rng = Random{ .seed = 42 };
    const seq1 = try repeatFasta(alu.items, n * 2);
    defer allocator.free(seq1);
    const seq2 = try randomFasta(&iub_chars, &iub_probs, n * 3, &rng);
    defer allocator.free(seq2);
    const seq3 = try randomFasta(&hs_chars, &hs_probs, n * 5, &rng);
    defer allocator.free(seq3);

    const checksum = computeChecksum(seq1) + computeChecksum(seq2) + computeChecksum(seq3);
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
