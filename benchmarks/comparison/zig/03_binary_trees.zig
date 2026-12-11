// Binary Trees Benchmark -- Zig port of the Seen reference
// benchmarks/production/03_binary_trees.seen.
//
// Real binary trees: every node owns two individually heap-allocated children
// (nullable owning pointers) and holds nothing but the two child links.
// Parameters: min_depth = 4, max_depth = 18 (stretch tree of depth 19).
// Checksum = total number of nodes counted by walking every tree.
// Every tree is freed by walking it, one free per node (Seen and Rust free the
// same nodes in the same order through automatic drop).
//
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
//
// Differences from Seen: nodes are allocated with std.heap.c_allocator
// (libc malloc/free) via create/destroy; output goes through libc printf.
const std = @import("std");

const allocator = std.heap.c_allocator;

const TreeNode = struct {
    left: ?*TreeNode,
    right: ?*TreeNode,
};

fn bottomUpTree(depth: i64) !*TreeNode {
    const node = try allocator.create(TreeNode);
    node.* = .{ .left = null, .right = null };
    if (depth > 0) {
        node.left = try bottomUpTree(depth - 1);
        node.right = try bottomUpTree(depth - 1);
    }
    return node;
}

fn itemCheck(node: *const TreeNode) i64 {
    const left = node.left orelse return 1;
    return 1 + itemCheck(left) + itemCheck(node.right.?);
}

fn freeTree(node: *TreeNode) void {
    if (node.left) |left| {
        freeTree(left);
        freeTree(node.right.?);
    }
    allocator.destroy(node);
}

fn powerOfTwo(n: i64) i64 {
    var result: i64 = 1;
    var i: i64 = 0;
    while (i < n) : (i += 1) result *= 2;
    return result;
}

fn runBinaryTrees(min_depth: i64, max_depth: i64) !i64 {
    const stretch_tree = try bottomUpTree(max_depth + 1);
    var total_check: i64 = itemCheck(stretch_tree);
    freeTree(stretch_tree);

    const long_lived_tree = try bottomUpTree(max_depth);

    var depth: i64 = min_depth;
    while (depth <= max_depth) : (depth += 2) {
        const iterations = powerOfTwo(max_depth - depth + min_depth);
        var check: i64 = 0;
        var i: i64 = 0;
        while (i < iterations) : (i += 1) {
            const temp_tree = try bottomUpTree(depth);
            check += itemCheck(temp_tree);
            freeTree(temp_tree);
        }
        total_check += check;
    }

    total_check += itemCheck(long_lived_tree);
    freeTree(long_lived_tree);
    return total_check;
}

pub fn main() !void {
    const min_depth: i64 = 4;
    const max_depth: i64 = 18;
    const checksum = try runBinaryTrees(min_depth, max_depth);
    _ = std.c.printf("Checksum: %lld\n", @as(c_longlong, checksum));
}
