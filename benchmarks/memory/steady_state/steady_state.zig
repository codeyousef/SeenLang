// steady_state (Zig) - does RSS stay flat in a long-running bounded cache?
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * a cache of at most CAP = 100,000 entries: hash map key -> small heap
//     object (3 x 64-bit fields), plus a ring buffer of keys for FIFO eviction;
//   * ROUNDS = 50 rounds of PER_ROUND = 200,000 steps (10,000,000 in total).
//     Each step: if the cache is full, evict the oldest key (remove from the
//     map, fold and free its object); insert a new unique key with a freshly
//     allocated object; look up one pseudo-random live key and fold its value;
//   * RSS is sampled after every round: rss_round_NN_kb is printed for rounds
//     1, 5, 10, ..., 50 and rss_steady_min_kb / rss_steady_max_kb cover rounds
//     26..50 (the second half);
//   * finally every entry is removed and freed and the map is destroyed
//     (rss_after_free_kb).
//
// Zig facilities used: std.array_hash_map.Auto(i64, *Entry) (the standard
// insertion-ordered hash map, formerly std.AutoArrayHashMapUnmanaged;
// ensureTotalCapacity, put, get, fetchSwapRemove), allocator.create/destroy
// with std.heap.c_allocator (glibc malloc) per entry, an allocator-owned
// []i64 ring.
// Why not std.AutoHashMap: its open-addressing table only clears tombstones
// when it runs out of free slots, and under this continuous insert/evict
// workload it degrades badly in Zig 0.17 (measured: 2 of the 50 rounds took
// 1.8 s; the full run did not finish in 120 s). The array hash map removes
// without tombstones and is the standard-library answer for this pattern.
// RSS is read from /proc/self/statm through libc (the program links libc).

const std = @import("std");

const Entry = struct {
    key: i64,
    x: i64,
    y: i64,
};

extern "c" fn open(path: [*:0]const u8, flags: c_int, ...) c_int;
extern "c" fn read(fd: c_int, buf: [*]u8, count: usize) isize;
extern "c" fn close(fd: c_int) c_int;
extern "c" fn printf(fmt: [*:0]const u8, ...) c_int;

// Resident set size in kB: second field of /proc/self/statm times 4 (4 kB
// pages). Uses open/read on a stack buffer: no heap allocation, so measuring
// does not disturb the allocator state being measured.
fn rssKb() i64 {
    const fd = open("/proc/self/statm", 0);
    if (fd < 0) return -1;
    var buf: [256]u8 = undefined;
    const got = read(fd, &buf, buf.len - 1);
    _ = close(fd);
    const n: usize = if (got > 0) @intCast(got) else 0;
    var i: usize = 0;
    while (i < n and buf[i] != ' ') : (i += 1) {}
    i += 1;
    var pages: i64 = 0;
    while (i < n and buf[i] >= '0' and buf[i] <= '9') : (i += 1) {
        pages = pages * 10 + @as(i64, buf[i] - '0');
    }
    return pages * 4;
}

pub fn main() !void {
    const allocator = std.heap.c_allocator;
    const CAP: i64 = 100000;
    const ROUNDS: i64 = 50;
    const PER_ROUND: i64 = 200000;
    const MODULUS: i64 = 1000000007;

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    const prime = try allocator.create(i64);
    prime.* = 0;
    std.mem.doNotOptimizeAway(prime);
    allocator.destroy(prime);

    _ = printf("Metric rss_before_kb: %lld\n", @as(c_longlong, rssKb()));

    var map: std.array_hash_map.Auto(i64, *Entry) = .empty;
    try map.ensureTotalCapacity(allocator, @intCast(CAP));
    const ring = try allocator.alloc(i64, @intCast(CAP));
    @memset(ring, 0);
    var head: usize = 0;
    var count: i64 = 0;
    var rng: i64 = 42;
    var checksum: i64 = 0;
    var g: i64 = 0;
    var steady_min: i64 = 0;
    var steady_max: i64 = 0;

    var round: i64 = 1;
    while (round <= ROUNDS) : (round += 1) {
        var s: i64 = 0;
        while (s < PER_ROUND) : (s += 1) {
            rng = @rem(rng * 48271, 2147483647);
            const key = @rem(g * 2654435761, 1099511627776) + 1;
            if (count == CAP) {
                const old = map.fetchSwapRemove(ring[head]).?.value;
                checksum = @rem(checksum * 31 + old.x + old.y, MODULUS);
                allocator.destroy(old);
            } else {
                count += 1;
            }
            const entry = try allocator.create(Entry);
            entry.* = .{ .key = key, .x = @rem(rng, 1000003), .y = @rem(g, 1000) };
            try map.put(allocator, key, entry);
            ring[head] = key;
            head += 1;
            if (head == @as(usize, @intCast(CAP))) head = 0;
            const probe = ring[@intCast(@rem(rng, CAP))];
            if (probe != 0) {
                checksum = @rem(checksum + map.get(probe).?.x, MODULUS);
            }
            g += 1;
        }
        const rss = rssKb();
        if (round == 1 or @rem(round, 5) == 0) {
            _ = printf("Metric rss_round_%02lld_kb: %lld\n", @as(c_longlong, round), @as(c_longlong, rss));
        }
        if (round > @divTrunc(ROUNDS, 2)) {
            if (steady_min == 0 or rss < steady_min) steady_min = rss;
            if (rss > steady_max) steady_max = rss;
        }
    }
    _ = printf("Metric rss_steady_min_kb: %lld\n", @as(c_longlong, steady_min));
    _ = printf("Metric rss_steady_max_kb: %lld\n", @as(c_longlong, steady_max));

    for (ring) |key| {
        if (key != 0) {
            const old = map.fetchSwapRemove(key).?.value;
            checksum = @rem(checksum * 31 + old.x + old.y, MODULUS);
            allocator.destroy(old);
        }
    }
    map.deinit(allocator);
    allocator.free(ring);
    _ = printf("Metric rss_after_free_kb: %lld\n", @as(c_longlong, rssKb()));
    _ = printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
