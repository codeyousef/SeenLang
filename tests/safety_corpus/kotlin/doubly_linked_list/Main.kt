// SAFE: doubly linked list with removal from the middle and traversal in
// both directions.
class DNode(val value: Long, var prev: DNode?, var next: DNode? = null)

class DList {
    var head: DNode? = null
    var tail: DNode? = null
    var len = 0L

    fun pushBack(value: Long): DNode {
        val node = DNode(value, tail)
        val t = tail
        if (t == null) head = node else t.next = node
        tail = node
        len += 1
        return node
    }

    fun unlink(node: DNode): Long {
        val prev = node.prev
        val next = node.next
        if (prev == null) head = next else prev.next = next
        if (next == null) tail = prev else next.prev = prev
        len -= 1
        return node.value
    }
}

fun main() {
    val list = DList()
    for (i in 1..9) {
        list.pushBack(i.toLong())
    }
    var removed = 0L
    var cur = list.head
    while (cur != null) {
        val next = cur.next
        if (cur.value % 3 == 0L) {
            removed += list.unlink(cur)
        }
        cur = next
    }
    var forward = 0L
    cur = list.head
    while (cur != null) {
        forward = (forward * 10 + cur.value) % 1000003
        cur = cur.next
    }
    var backward = 0L
    cur = list.tail
    while (cur != null) {
        backward = (backward * 10 + cur.value) % 1000003
        cur = cur.prev
    }
    println("checksum=${forward * 1000003 + backward + removed * list.len}")
}
