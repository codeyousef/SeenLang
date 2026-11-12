// SAFE: a method iterates over one field of an object and calls another
// method of the same object for every element.
class Item(var qty: Int, val price: Int)

class Inventory {
    val items = mutableListOf<Item>()
    var total = 0
    val log = mutableListOf<Int>()

    fun record(amount: Int): Int {
        total += amount
        log.add(total)
        return total
    }

    fun audit(): Int {
        var n = 0
        for (item in items) {
            record(item.qty * item.price)
            item.qty -= 1
            n += 1
        }
        return n
    }
}

fun main() {
    val inv = Inventory()
    for (i in 0 until 8) {
        inv.items.add(Item(i + 2, 3 * i + 5))
    }
    var audited = 0
    for (round in 0 until 3) {
        audited += inv.audit()
    }
    var mix = 0L
    for (entry in inv.log) {
        mix = (mix * 7 + entry) % 1000003
    }
    println("checksum=${mix * 1000 + audited + inv.total % 100}")
}
