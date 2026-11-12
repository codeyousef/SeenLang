// SAFE: self-referential object. The cursor owns its words and also holds
// references to two of them (the current word and the longest word so far).
class Word(val text: String, var hits: Int = 0)

class Cursor(val words: MutableList<Word>, var index: Int, var current: Word, var longest: Word) {
    fun advance(): Boolean {
        if (index + 1 >= words.size) {
            return false
        }
        index += 1
        current = words[index]
        current.hits += 1
        if (current.text.length > longest.text.length) {
            longest = current
        }
        return true
    }
}

fun makeCursor(): Cursor {
    val words = mutableListOf(Word("a"), Word("graph"), Word("of"), Word("references"), Word("works"))
    val first = words[0]
    first.hits = 1
    return Cursor(words, 0, first, first)
}

fun main() {
    val cursor = makeCursor()
    var steps = 0
    while (cursor.advance()) {
        steps += 1
        cursor.words.add(Word("x"))
        if (steps >= 6) {
            break
        }
    }
    cursor.longest.hits += 100
    var total = 0
    for (i in 0 until cursor.words.size) {
        total += cursor.words[i].hits * (i + 1)
    }
    println("checksum=${total * 1000 + cursor.longest.text.length * 10 + cursor.current.text.length}")
}
