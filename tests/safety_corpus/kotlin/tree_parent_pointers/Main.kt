// SAFE: tree whose nodes point at both their children and their parent.
class TNode(val value: Int) {
    var sum = 0
    var parent: TNode? = null
    val children = mutableListOf<TNode>()
}

fun depth(node: TNode): Int {
    var d = 0
    var p = node.parent
    while (p != null) {
        d += 1
        p = p.parent
    }
    return d
}

fun main() {
    val n = 10
    val nodes = List(n) { TNode(it * it + 1) }
    for (i in 1 until n) {
        nodes[i].parent = nodes[(i - 1) / 2]
        nodes[(i - 1) / 2].children.add(nodes[i])
    }
    var depths = 0
    for (i in 0 until n) {
        depths += depth(nodes[i]) * (i + 1)
    }
    for (node in nodes) {
        var p = node.parent
        while (p != null) {
            p.sum += node.value
            p = p.parent
        }
    }
    val root = nodes[0]
    var kids = 0
    for (c in root.children) {
        kids += c.sum
    }
    println("checksum=${depths * 1000000 + root.sum * 1000 + kids}")
}
