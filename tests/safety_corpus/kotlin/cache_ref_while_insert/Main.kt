// SAFE: a cache hands out references to its entries and stays insertable
// while those references are held. Idiomatic Kotlin (garbage collected).
class Blob(val key: Int, var size: Int, var hits: Int)

class Cache {
    val entries = mutableListOf<Blob>()

    fun getOrCreate(key: Int): Blob {
        for (e in entries) {
            if (e.key == key) {
                e.hits += 1
                return e
            }
        }
        val blob = Blob(key, key * 16 + 8, 1)
        entries.add(blob)
        return blob
    }
}

fun main() {
    val cache = Cache()
    val first = cache.getOrCreate(1)
    val second = cache.getOrCreate(2)
    for (k in 3 until 200) {
        val b = cache.getOrCreate(k)
        first.size += b.size % 5
    }
    second.hits += cache.getOrCreate(1).hits
    first.hits += cache.getOrCreate(2).hits
    var total = 0
    for (e in cache.entries) {
        total += e.hits * e.key + e.size % 3
    }
    println("checksum=${total * 1000 + first.size % 1000}")
}
