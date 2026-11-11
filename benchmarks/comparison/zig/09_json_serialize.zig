// JSON Serialization Benchmark -- Zig port of the Seen reference
// benchmarks/production/09_json_serialize.seen.
//
// Parameters: n = 5,000,000 objects, serialized one at a time into a reused
// growable byte buffer (std.ArrayList(u8), cleared per object, capacity kept).
// Object i: {"id":i,"name":"Objecti","value":<i * 0.125 with exactly 6
// fractional digits>,"active":<i even>,"tags":["tag1",...,"tag5"]}.
// checksum += length + byte at (i % length), per object.
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: Seen materializes a fresh contiguous string per
// object (StringBuilder.toString) and releases it; in Zig the reused
// contiguous buffer already is the string (buf.items), so no extra
// copy/allocation is made. Integers and the float are formatted with
// std.fmt ("{d}" / "{d:.6}") straight into the buffer. Memory comes from
// std.heap.c_allocator (libc malloc); output goes through libc printf.
const std = @import("std");

const allocator = std.heap.c_allocator;

fn serializeInto(buf: *std.ArrayList(u8), id: i64, value: f64, active: bool, tags_json: []const u8) !void {
    try buf.appendSlice(allocator, "{\"id\":");
    try buf.print(allocator, "{d}", .{id});
    try buf.appendSlice(allocator, ",\"name\":\"Object");
    try buf.print(allocator, "{d}", .{id});
    try buf.appendSlice(allocator, "\",\"value\":");
    try buf.print(allocator, "{d:.6}", .{value});
    if (active) {
        try buf.appendSlice(allocator, ",\"active\":true,\"tags\":[");
    } else {
        try buf.appendSlice(allocator, ",\"active\":false,\"tags\":[");
    }
    try buf.appendSlice(allocator, tags_json);
    try buf.appendSlice(allocator, "]}");
}

fn benchmarkJson(n: i64) !i64 {
    const tags_json = "\"tag1\",\"tag2\",\"tag3\",\"tag4\",\"tag5\"";
    var buf: std.ArrayList(u8) = .empty;
    defer buf.deinit(allocator);
    var checksum: i64 = 0;
    var i: i64 = 0;
    while (i < n) : (i += 1) {
        buf.clearRetainingCapacity();
        const active = @rem(i, 2) == 0;
        const value = @as(f64, @floatFromInt(i)) * 0.125;
        try serializeInto(&buf, i, value, active, tags_json);
        const text = buf.items;
        const len: i64 = @intCast(text.len);
        checksum += len + text[@intCast(@rem(i, len))];
    }
    return checksum;
}

pub fn main() !void {
    const n: i64 = 5_000_000;
    const checksum = try benchmarkJson(n);
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
