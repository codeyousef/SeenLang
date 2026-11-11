// SAFE: callbacks that mutate shared state. Same structure as the Seen
// program: named functions passed as values, state passed as an argument.
class Stats(var total: Int = 0, var count: Int = 0, var resets: Int = 0)

fun onItem(stats: Stats, x: Int): Int {
    stats.total += x
    stats.count += 1
    return stats.count
}

fun onReset(stats: Stats, x: Int): Int {
    stats.total = 0
    stats.resets += 1
    return stats.resets
}

fun drive(values: List<Int>, stats: Stats, item: (Stats, Int) -> Int, reset: (Stats, Int) -> Int): Int {
    var calls = 0
    for (v in values) {
        if (v < 0) {
            reset(stats, v)
        } else {
            item(stats, v)
        }
        calls += 1
    }
    return calls
}

fun main() {
    val values = mutableListOf<Int>()
    for (i in 0 until 30) {
        if (i % 7 == 3) {
            values.add(-1)
        } else {
            values.add(i * 3 + 1)
        }
    }
    val stats = Stats()
    val calls = drive(values, stats, ::onItem, ::onReset)
    val mid = stats.total
    onItem(stats, 1000)
    val checksum = (stats.total + mid) * 10000 + stats.count * 100 + stats.resets * 10 + calls % 10
    println("checksum=$checksum")
}
