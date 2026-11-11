// HTTP Echo Benchmark -- Zig port of the Seen reference
// benchmarks/production/10_http_echo.seen.
//
// Parameters: n = 20,000,000 simulated responses. Each response is built by
// appending header prefix + echoed body + suffix into a reused growable byte
// buffer (std.ArrayList(u8), cleared per request, capacity kept).
// checksum += length + byte at (i % length), per response.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: Seen materializes a fresh contiguous string per
// response (StringBuilder.toString) and releases it; in Zig the reused
// contiguous buffer already is the string (buf.items), so no extra
// copy/allocation is made. Memory comes from std.heap.c_allocator
// (libc malloc); output goes through libc printf.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn benchmarkHttp(n: i64) !i64 {
    const test_data = "{\"user\":\"test\",\"action\":\"ping\",\"timestamp\":1234567890}";
    const prefix = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nServer: Seen/1.0\r\n\r\n{\"echo\":\"";
    const middle = "\",\"seq\":";
    const suffix = "}";
    var buf: std.ArrayList(u8) = .empty;
    defer buf.deinit(allocator);
    var checksum: i64 = 0;
    var i: i64 = 0;
    while (i < n) : (i += 1) {
        buf.clearRetainingCapacity();
        try buf.appendSlice(allocator, prefix);
        try buf.appendSlice(allocator, test_data);
        try buf.appendSlice(allocator, middle);
        try buf.print(allocator, "{d}", .{i});
        try buf.appendSlice(allocator, suffix);
        const text = buf.items;
        const len: i64 = @intCast(text.len);
        checksum += len + text[@intCast(@rem(i, len))];
    }
    return checksum;
}

pub fn main() !void {
    const n: i64 = 20_000_000;
    const checksum = try benchmarkHttp(n);
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
