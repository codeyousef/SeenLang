// Zig port of the Seen reference benchmarks/production/18_lru_same_map.seen.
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
// Zig: []i64 slices from std.heap.c_allocator, bounds-checked (ReleaseSafe).
// Protocol: one `Checksum:` line. Differences from Seen: head/tail are i64
// variables passed by pointer (Seen uses one-element arrays).

const std = @import("std");

const allocator = std.heap.c_allocator;

const MASK: usize = (1 << 18) - 1;
const EMPTY: i64 = -1;

fn mapHome(key: i64) usize {
    return @as(usize, @intCast((key * 2654435761) >> 12)) & MASK;
}

fn mapFind(mkeys: []const i64, key: i64) i64 {
    var i = mapHome(key);
    while (true) {
        const k = mkeys[i];
        if (k == key) return @intCast(i);
        if (k == EMPTY) return -1;
        i = (i + 1) & MASK;
    }
}

fn mapGet(mkeys: []const i64, mvals: []const i64, key: i64) i64 {
    const i = mapFind(mkeys, key);
    if (i < 0) return -1;
    return mvals[@intCast(i)];
}

fn mapInsert(mkeys: []i64, mvals: []i64, key: i64, value: i64) void {
    var i = mapHome(key);
    while (true) {
        const k = mkeys[i];
        if (k == EMPTY or k == key) {
            mkeys[i] = key;
            mvals[i] = value;
            return;
        }
        i = (i + 1) & MASK;
    }
}

// Backward-shift deletion: move later entries of the probe run into the
// hole unless their home slot lies cyclically in (hole, entry].
fn mapRemove(mkeys: []i64, mvals: []i64, key: i64) void {
    const found = mapFind(mkeys, key);
    if (found < 0) return;
    var i: usize = @intCast(found);
    while (true) {
        var j = i;
        while (true) {
            j = (j + 1) & MASK;
            const kj = mkeys[j];
            if (kj == EMPTY) {
                mkeys[i] = EMPTY;
                return;
            }
            const h = mapHome(kj);
            const stays = if (i <= j) (i < h and h <= j) else (i < h or h <= j);
            if (!stays) break;
        }
        mkeys[i] = mkeys[j];
        mvals[i] = mvals[j];
        i = j;
    }
}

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
    const mkeys = try filled(MASK + 1, EMPTY);
    defer allocator.free(mkeys);
    const mvals = try filled(MASK + 1, 0);
    defer allocator.free(mvals);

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
            const node_idx = mapGet(mkeys, mvals, key);
            if (node_idx >= 0) {
                checksum += values[@intCast(node_idx)];
                moveToFront(node_idx, prev, next, &head, &tail);
            }
        } else {
            // PUT
            const exist_idx = mapGet(mkeys, mvals, key);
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
                    mapRemove(mkeys, mvals, old_key);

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
                mapInsert(mkeys, mvals, key, node_idx);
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
