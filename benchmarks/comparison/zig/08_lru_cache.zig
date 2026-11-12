// LRU Cache Benchmark -- Zig port of the Seen reference
// benchmarks/production/08_lru_cache.seen.
//
// Parameters: 10,000,000 operations, capacity 100,000, 70% get / 30% put
// (by i % 10), keys from a 31-bit LCG (seed 42, state = (state * 1103515245
// + 12345) mod 2^31, key = state mod 200003). Checksum = sum of values
// returned by successful gets.
//
// The key -> node index map is Zig's standard-library hash map,
// std.AutoHashMap(i64, i64), with its default hash function, pre-sized with
// ensureTotalCapacity(capacity * 2) like Seen's HashMap<Int, Int>(capacity * 2).
// The doubly-linked list is the same parallel-array design as Seen
// (keys/values/prev/next arrays of i64 plus a free list of i64 indices).
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: memory comes from std.heap.c_allocator (libc malloc);
// head/tail are plain i64 variables passed by pointer (Seen uses one-element
// arrays only because it has no other way to pass an Int by reference);
// output goes through libc printf.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn moveToFront(node_idx: i64, prev: []i64, next: []i64, head: *i64, tail: *i64) void {
    if (node_idx == head.*) return;
    const node: usize = @intCast(node_idx);
    // Unlink from current position
    const p = prev[node];
    const nx = next[node];
    if (p >= 0) next[@intCast(p)] = nx;
    if (nx >= 0) prev[@intCast(nx)] = p;
    if (node_idx == tail.*) tail.* = p;
    // Link at front
    prev[node] = -1;
    next[node] = head.*;
    const h = head.*;
    if (h >= 0) prev[@intCast(h)] = node_idx;
    head.* = node_idx;
}

fn filled(n: usize, value: i64) ![]i64 {
    const data = try allocator.alloc(i64, n);
    @memset(data, value);
    return data;
}

fn benchmarkLru(n: i64, capacity: usize) !i64 {
    var map = std.AutoHashMap(i64, i64).init(allocator);
    defer map.deinit();
    try map.ensureTotalCapacity(@intCast(capacity * 2));

    // Parallel arrays for the doubly-linked list nodes
    const keys = try filled(capacity, 0);
    defer allocator.free(keys);
    const values = try filled(capacity, 0);
    defer allocator.free(values);
    const prev = try filled(capacity, -1);
    defer allocator.free(prev);
    const next = try filled(capacity, -1);
    defer allocator.free(next);

    // Free list: initially all indices are free
    const free_list = try filled(capacity, 0);
    defer allocator.free(free_list);
    var free_count: usize = capacity;
    for (free_list, 0..) |*slot, fi| slot.* = @intCast(fi);

    var head: i64 = -1;
    var tail: i64 = -1;
    var checksum: i64 = 0;

    // LCG (31-bit state, never overflows 64 bits); keys fall in [0, key_space)
    // with key_space ~ 2x capacity so that gets hit and puts evict.
    const key_space: i64 = 200003;
    var rng: i64 = 42;

    var i: i64 = 0;
    while (i < n) : (i += 1) {
        rng = @rem(rng * 1103515245 + 12345, 2147483648);
        const key = @rem(rng, key_space);

        // 70% get, 30% put based on i % 10
        if (@rem(i, 10) < 7) {
            // GET
            const node_idx = map.get(key) orelse -1;
            if (node_idx >= 0) {
                checksum += values[@intCast(node_idx)];
                moveToFront(node_idx, prev, next, &head, &tail);
            }
        } else {
            // PUT
            const exist_idx = map.get(key) orelse -1;
            if (exist_idx >= 0) {
                // Update existing
                values[@intCast(exist_idx)] = key * 2;
                moveToFront(exist_idx, prev, next, &head, &tail);
            } else {
                // Insert new
                var node_idx: i64 = -1;
                if (free_count > 0) {
                    free_count -= 1;
                    node_idx = free_list[free_count];
                }
                if (node_idx < 0) {
                    // Evict LRU (tail)
                    node_idx = tail;
                    const old_key = keys[@intCast(node_idx)];
                    _ = map.remove(old_key);

                    const p = prev[@intCast(node_idx)];
                    tail = p;
                    if (p >= 0) {
                        next[@intCast(p)] = -1;
                    } else {
                        head = -1;
                    }
                }

                const node: usize = @intCast(node_idx);
                keys[node] = key;
                values[node] = key * 2;
                prev[node] = -1;
                const h = head;
                next[node] = h;
                if (h >= 0) prev[@intCast(h)] = node_idx;
                head = node_idx;
                if (tail < 0) tail = node_idx;
                try map.put(key, node_idx);
            }
        }
    }

    return checksum;
}

pub fn main() !void {
    const n: i64 = 10_000_000;
    const capacity: usize = 100_000;
    const checksum = try benchmarkLru(n, capacity);
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
