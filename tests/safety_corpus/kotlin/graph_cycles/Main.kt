// SAFE: graph with cycles. Nodes hold direct references to their neighbours
// and are mutated through them.
class GNode(val id: Long, var weight: Long) {
    var visited = false
    val edges = mutableListOf<GNode>()
}

fun main() {
    val n = 6
    val nodes = List(n) { GNode(it.toLong(), it + 1L) }
    for (i in 0 until n) {
        nodes[i].edges.add(nodes[(i + 1) % n])
        nodes[i].edges.add(nodes[(i * 3 + 1) % n])
    }
    var order = 0L
    val stack = ArrayDeque<GNode>()
    stack.addLast(nodes[0])
    while (stack.isNotEmpty()) {
        val cur = stack.removeLast()
        if (!cur.visited) {
            cur.visited = true
            order = (order * 31 + cur.id + 1) % 1000003
            for (e in cur.edges) {
                stack.addLast(e)
            }
        }
    }
    for (node in nodes) {
        for (e in node.edges) {
            e.weight += node.weight
        }
    }
    var total = 0L
    for (node in nodes) {
        total += node.weight * (node.id + 1)
    }
    println("checksum=${order * 100000 + total}")
}
