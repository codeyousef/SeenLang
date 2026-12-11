// Binary Trees Benchmark
// Port of the Seen reference benchmarks/production/03_binary_trees.seen.
// Real binary trees: every node is one individual heap allocation (global
// operator new) and owns two nullable child pointers; nodes hold nothing but
// the two child links. Every tree is freed by walking it (free_tree), one
// delete per node (Seen and Rust drop the same nodes automatically).
// Parameters: min_depth = 4, max_depth = 18.
// Checksum = total number of nodes counted by walking every tree.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: Seen's TreeNode? is a nullable owning
// reference; here it is a plain pointer that is nullptr for "None".
#include <cstdint>
#include <cstdio>

struct TreeNode {
    TreeNode* left;
    TreeNode* right;
};

static TreeNode* bottom_up_tree(int64_t depth) {
    TreeNode* node = new TreeNode{nullptr, nullptr};
    if (depth > 0) {
        node->left = bottom_up_tree(depth - 1);
        node->right = bottom_up_tree(depth - 1);
    }
    return node;
}

static int64_t item_check(const TreeNode* node) {
    if (node->left == nullptr) {
        return 1;
    }
    return 1 + item_check(node->left) + item_check(node->right);
}

static void free_tree(TreeNode* node) {
    if (node->left != nullptr) {
        free_tree(node->left);
        free_tree(node->right);
    }
    delete node;
}

static int64_t power_of_two(int64_t n) {
    int64_t result = 1;
    for (int64_t i = 0; i < n; i++) {
        result *= 2;
    }
    return result;
}

static int64_t run_binary_trees(int64_t min_depth, int64_t max_depth) {
    TreeNode* stretch_tree = bottom_up_tree(max_depth + 1);
    int64_t total_check = item_check(stretch_tree);
    free_tree(stretch_tree);

    TreeNode* long_lived_tree = bottom_up_tree(max_depth);

    for (int64_t depth = min_depth; depth <= max_depth; depth += 2) {
        const int64_t iterations = power_of_two(max_depth - depth + min_depth);
        int64_t check = 0;
        for (int64_t i = 0; i < iterations; i++) {
            TreeNode* temp_tree = bottom_up_tree(depth);
            check += item_check(temp_tree);
            free_tree(temp_tree);
        }
        total_check += check;
    }

    total_check += item_check(long_lived_tree);
    free_tree(long_lived_tree);
    return total_check;
}

int main() {
    const int64_t min_depth = 4;
    const int64_t max_depth = 18;
    std::printf("Checksum: %lld\n", static_cast<long long>(run_binary_trees(min_depth, max_depth)));
    return 0;
}
