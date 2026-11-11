// Binary Trees Benchmark
// Port of the Seen reference benchmarks/production/03_binary_trees.seen.
// Real binary trees: every node owns two individually heap-allocated children
// (Option<Box<TreeNode>>, default global allocator, one allocation per node).
// Nodes hold only the two child links. Parameters: min depth 4, max depth 18
// (stretch tree depth 19). Checksum = total number of nodes counted by walking
// every tree.
// Protocol: the workload runs exactly once and prints one `Checksum:` line;
// the external runner measures process wall time and peak RSS.
// Differences from Seen: trees are freed by Drop of Option<Box<TreeNode>>
// (the compiler-generated recursive drop glue) at the point where Seen calls
// its explicit recursive free_tree; the walk and the frees are the same.

struct TreeNode {
    left: Option<Box<TreeNode>>,
    right: Option<Box<TreeNode>>,
}

fn bottom_up_tree(depth: i64) -> Box<TreeNode> {
    let mut node = Box::new(TreeNode {
        left: None,
        right: None,
    });
    if depth > 0 {
        node.left = Some(bottom_up_tree(depth - 1));
        node.right = Some(bottom_up_tree(depth - 1));
    }
    node
}

fn item_check(node: &TreeNode) -> i64 {
    match (&node.left, &node.right) {
        (Some(left), Some(right)) => 1 + item_check(left) + item_check(right),
        _ => 1,
    }
}

fn power_of_two(n: i64) -> i64 {
    let mut result = 1;
    for _ in 0..n {
        result *= 2;
    }
    result
}

fn run_binary_trees(min_depth: i64, max_depth: i64) -> i64 {
    let stretch_tree = bottom_up_tree(max_depth + 1);
    let mut total_check = item_check(&stretch_tree);
    drop(stretch_tree);

    let long_lived_tree = bottom_up_tree(max_depth);

    let mut depth = min_depth;
    while depth <= max_depth {
        let iterations = power_of_two(max_depth - depth + min_depth);
        let mut check = 0;
        for _ in 0..iterations {
            let temp_tree = bottom_up_tree(depth);
            check += item_check(&temp_tree);
            drop(temp_tree);
        }
        total_check += check;
        depth += 2;
    }

    total_check += item_check(&long_lived_tree);
    drop(long_lived_tree);
    total_check
}

fn main() {
    let min_depth = 4;
    let max_depth = 18;
    println!("Checksum: {}", run_binary_trees(min_depth, max_depth));
}
