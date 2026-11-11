// footprint (Zig) - resident memory of three common data structures.
//
// Workload (identical in the Seen, Rust, C++ and Zig versions); each phase
// builds the structure, reports RSS, folds a checksum over it, frees it and
// reports RSS again before the next phase starts:
//   1. 10,000,000 records { i64, i64, f64 } in an array;
//   2. a 1,000,000-entry hash map i64 -> i64;
//   3. 1,000,000 short strings "item-<i>" (6-11 bytes) in an array.
// "*_delta_kb" is RSS after building minus RSS just before that phase.
// An optional argument (structs | hashmap | strings) runs a single phase in a
// fresh process, so that memory retained from an earlier phase cannot be
// reused by (and hide the cost of) a later one. Default: all three, in order.
//
// Zig facilities used (allocator: std.heap.c_allocator = glibc malloc):
//   1. std.ArrayList(Rec) (contiguous, 24 bytes/record), initCapacity;
//   2. std.AutoHashMap(i64, i64) (open addressing, Wyhash), ensureTotalCapacity;
//   3. std.ArrayList([]u8), each element formatted with std.fmt.bufPrint into
//      a stack buffer and copied with allocator.dupe (one exact-size heap
//      allocation per string), freed individually. (std.fmt.allocPrint was
//      not used: with c_allocator in Zig 0.17 it left ~170 bytes resident per
//      10-byte string, which would misrepresent Zig.)
// RSS is read from /proc/self/statm through libc (the program links libc).

const std = @import("std");

const Rec = struct {
    a: i64,
    b: i64,
    c: f64,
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

fn structsPhase(allocator: std.mem.Allocator, n: i64, modulus: i64) !i64 {
    const base = rssKb();
    var recs = try std.ArrayList(Rec).initCapacity(allocator, @intCast(n));
    var i: i64 = 0;
    while (i < n) : (i += 1) {
        recs.appendAssumeCapacity(.{ .a = i, .b = i * 3, .c = @as(f64, @floatFromInt(@rem(i, 1000))) * 0.25 });
    }
    const built = rssKb();
    _ = printf("Metric rss_structs_kb: %lld\n", @as(c_longlong, built));
    _ = printf("Metric rss_structs_delta_kb: %lld\n", @as(c_longlong, built - base));
    var sum: i64 = 0;
    for (recs.items) |rec| {
        sum = @rem(sum + rec.a + rec.b + @as(i64, @intFromFloat(rec.c * 4.0)), modulus);
    }
    recs.deinit(allocator);
    _ = printf("Metric rss_after_structs_free_kb: %lld\n", @as(c_longlong, rssKb()));
    return sum;
}

fn hashmapPhase(allocator: std.mem.Allocator, n: i64, modulus: i64) !i64 {
    const base = rssKb();
    var map = std.AutoHashMap(i64, i64).init(allocator);
    try map.ensureTotalCapacity(@intCast(n));
    var i: i64 = 0;
    while (i < n) : (i += 1) {
        try map.put(@rem(i * 2654435761, 1099511627776), i);
    }
    const built = rssKb();
    _ = printf("Metric rss_hashmap_kb: %lld\n", @as(c_longlong, built));
    _ = printf("Metric rss_hashmap_delta_kb: %lld\n", @as(c_longlong, built - base));
    var sum: i64 = 0;
    i = 0;
    while (i < n) : (i += 1) {
        const v = map.get(@rem(i * 2654435761, 1099511627776)) orelse -1;
        sum = @rem(sum * 31 + v, modulus);
    }
    map.deinit();
    _ = printf("Metric rss_after_hashmap_free_kb: %lld\n", @as(c_longlong, rssKb()));
    return sum;
}

fn stringsPhase(allocator: std.mem.Allocator, n: i64, modulus: i64) !i64 {
    const base = rssKb();
    var strs = try std.ArrayList([]u8).initCapacity(allocator, @intCast(n));
    var scratch: [32]u8 = undefined;
    var i: i64 = 0;
    while (i < n) : (i += 1) {
        const text = try std.fmt.bufPrint(&scratch, "item-{d}", .{i});
        strs.appendAssumeCapacity(try allocator.dupe(u8, text));
    }
    const built = rssKb();
    _ = printf("Metric rss_strings_kb: %lld\n", @as(c_longlong, built));
    _ = printf("Metric rss_strings_delta_kb: %lld\n", @as(c_longlong, built - base));
    var sum: i64 = 0;
    for (strs.items) |s| {
        sum = @rem(sum * 31 + @as(i64, @intCast(s.len)) + @as(i64, s[s.len - 1]), modulus);
    }
    for (strs.items) |s| allocator.free(s);
    strs.deinit(allocator);
    _ = printf("Metric rss_after_strings_free_kb: %lld\n", @as(c_longlong, rssKb()));
    return sum;
}

pub fn main(init: std.process.Init.Minimal) !void {
    const allocator = std.heap.c_allocator;
    const MODULUS: i64 = 1000000007;
    // Optional argument: structs | hashmap | strings (default: all three).
    const argv = init.args.vector;
    const phase: []const u8 = if (argv.len > 1) std.mem.span(argv[1]) else "all";
    const all = std.mem.eql(u8, phase, "all");

    // Prime the allocator: allocate and free one small heap object before
    // anything is measured. glibc 2.44 malloc does not trim the heap after a
    // mass free when the process had never called free() before the structure
    // was built; every real program has, so all four versions do this
    // (README.md, "Allocator priming").
    const prime = try allocator.create(i64);
    prime.* = 0;
    std.mem.doNotOptimizeAway(prime);
    allocator.destroy(prime);

    _ = printf("Metric rss_baseline_kb: %lld\n", @as(c_longlong, rssKb()));
    var c1: i64 = 0;
    var c2: i64 = 0;
    var c3: i64 = 0;
    if (all or std.mem.eql(u8, phase, "structs")) c1 = try structsPhase(allocator, 10000000, MODULUS);
    if (all or std.mem.eql(u8, phase, "hashmap")) c2 = try hashmapPhase(allocator, 1000000, MODULUS);
    if (all or std.mem.eql(u8, phase, "strings")) c3 = try stringsPhase(allocator, 1000000, MODULUS);
    const checksum = @rem(@rem(c1 * 31 + c2, MODULUS) * 31 + c3, MODULUS);
    _ = printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
