// alloc_churn (Zig) - allocation churn of many small heap objects.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * a table of SLOTS = 100,000 live heap objects (4 fields, 32 bytes);
//   * STEPS = 20,000,000 times: pick a pseudo-random slot (MINSTD LCG), fold
//     the old object's fields into the checksum, free it, allocate a
//     replacement;
//   * finally fold and free every live object.
//
// Zig facilities used: allocator.create/destroy with std.heap.c_allocator
// (glibc malloc) per object; the table is an allocator-owned []*Node slice.
// RSS is read from /proc/self/statm through libc (the program links libc).

const std = @import("std");

const Node = struct {
    id: i64,
    a: i64,
    b: i64,
    w: f64,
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
    const SLOTS: i64 = 100000;
    const STEPS: i64 = 20000000;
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

    var rng: i64 = 42;
    var checksum: i64 = 0;
    const table = try allocator.alloc(*Node, @intCast(SLOTS));
    var i: i64 = 0;
    while (i < SLOTS) : (i += 1) {
        rng = @rem(rng * 48271, 2147483647);
        const node = try allocator.create(Node);
        node.* = .{ .id = i, .a = rng, .b = 0, .w = @as(f64, @floatFromInt(@rem(rng, 1000))) * 0.5 };
        table[@intCast(i)] = node;
    }
    _ = printf("Metric rss_live_kb: %lld\n", @as(c_longlong, rssKb()));

    var step: i64 = 0;
    while (step < STEPS) : (step += 1) {
        rng = @rem(rng * 48271, 2147483647);
        const slot: usize = @intCast(@rem(rng, SLOTS));
        const old = table[slot];
        checksum = @rem(checksum * 31 + old.id + @rem(old.a, 1000) + old.b + @as(i64, @intFromFloat(old.w * 2.0)), MODULUS);
        const nb = old.b + 1;
        allocator.destroy(old);
        const node = try allocator.create(Node);
        node.* = .{ .id = step, .a = rng, .b = nb, .w = @as(f64, @floatFromInt(@rem(rng, 1000))) * 0.5 };
        table[slot] = node;
    }
    _ = printf("Metric rss_end_kb: %lld\n", @as(c_longlong, rssKb()));

    for (table) |node| {
        checksum = @rem(checksum * 31 + node.id + node.b, MODULUS);
        allocator.destroy(node);
    }
    allocator.free(table);
    _ = printf("Metric rss_after_free_kb: %lld\n", @as(c_longlong, rssKb()));
    _ = printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
