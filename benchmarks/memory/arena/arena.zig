// arena (Zig) - arena / region (bump) allocation with bulk reset.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions):
//   * ROUNDS = 200 rounds; in each round allocate PER_ROUND = 250,000 nodes of
//     32 bytes (id, val, w: f64, prev pointer) from one arena, linking every
//     node to the previously allocated one;
//   * walk the list from the last node back to the first, folding the fields
//     into the checksum;
//   * reset the arena (bulk free) and start the next round.
// 50,000,000 arena allocations in total; 8 MB live per round.
//
// Zig facilities used: std.heap.ArenaAllocator over std.heap.c_allocator (glibc
// malloc), arena.allocator().create(Node), bulk reset with
// arena.reset(.retain_capacity) (which keeps one buffer large enough for the
// previous round, so later rounds never call malloc).
// RSS is read from /proc/self/statm through libc (the program links libc).

const std = @import("std");

const Node = struct {
    id: i64,
    val: i64,
    w: f64,
    prev: ?*Node,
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
    const ROUNDS: i64 = 200;
    const PER_ROUND: i64 = 250000;
    const MODULUS: i64 = 1000000007;

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    const prime = try std.heap.c_allocator.create(i64);
    prime.* = 0;
    std.mem.doNotOptimizeAway(prime);
    std.heap.c_allocator.destroy(prime);

    _ = printf("Metric rss_before_kb: %lld\n", @as(c_longlong, rssKb()));

    var arena = std.heap.ArenaAllocator.init(std.heap.c_allocator);
    const allocator = arena.allocator();
    var rng: i64 = 42;
    var checksum: i64 = 0;
    var round: i64 = 0;
    while (round < ROUNDS) : (round += 1) {
        var prev: ?*Node = null;
        var k: i64 = 0;
        while (k < PER_ROUND) : (k += 1) {
            rng = @rem(rng * 48271, 2147483647);
            const node = try allocator.create(Node);
            node.* = .{ .id = k, .val = rng, .w = @as(f64, @floatFromInt(@rem(rng, 1000))) * 0.5, .prev = prev };
            prev = node;
        }
        var cur = prev;
        while (cur) |node| {
            checksum = @rem(checksum * 31 + node.id + @rem(node.val, 1000) + @as(i64, @intFromFloat(node.w * 2.0)), MODULUS);
            cur = node.prev;
        }
        if (round == ROUNDS - 1) {
            _ = printf("Metric rss_arena_kb: %lld\n", @as(c_longlong, rssKb()));
        }
        _ = arena.reset(.retain_capacity);
    }
    arena.deinit();
    _ = printf("Metric rss_after_free_kb: %lld\n", @as(c_longlong, rssKb()));
    _ = printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
