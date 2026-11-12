// rss_return (Zig) - is memory returned to the OS after a large structure is freed?
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * record RSS (rss_before_kb);
//   * allocate N = 4,000,000 small heap nodes (4 x 64-bit fields, 32 bytes each),
//     held in an array of pointers; record RSS (rss_peak_kb);
//   * fold a checksum over all nodes;
//   * free every node in index order, then the array; record RSS
//     (rss_after_free_kb). rss_retained_kb = rss_after_free_kb - rss_before_kb.
// No malloc_trim or allocator tuning is used: this is each language's default
// behaviour. RSS is read without allocating, so the measurement itself cannot
// change what the allocator does.
//
// Zig facilities used: allocator.create/destroy with std.heap.c_allocator (glibc
// malloc) per node, held in an allocator-owned []*Node slice.
// RSS is read from /proc/self/statm through libc (the program links libc).

const std = @import("std");

const Node = struct {
    a: i64,
    b: i64,
    c: i64,
    d: i64,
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
    const N: i64 = 4000000;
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

    const before = rssKb();
    _ = printf("Metric rss_before_kb: %lld\n", @as(c_longlong, before));

    var rng: i64 = 42;
    const nodes = try allocator.alloc(*Node, @intCast(N));
    var i: i64 = 0;
    while (i < N) : (i += 1) {
        rng = @rem(rng * 48271, 2147483647);
        const node = try allocator.create(Node);
        node.* = .{ .a = i, .b = rng, .c = @rem(rng, 1000), .d = i * 2 };
        nodes[@intCast(i)] = node;
    }
    _ = printf("Metric rss_peak_kb: %lld\n", @as(c_longlong, rssKb()));

    var checksum: i64 = 0;
    for (nodes) |node| {
        checksum = @rem(checksum * 31 + node.a + @rem(node.b, 1000) + node.c + node.d, MODULUS);
    }

    for (nodes) |node| allocator.destroy(node);
    allocator.free(nodes);
    const after = rssKb();
    _ = printf("Metric rss_after_free_kb: %lld\n", @as(c_longlong, after));
    _ = printf("Metric rss_retained_kb: %lld\n", @as(c_longlong, after - before));
    _ = printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
