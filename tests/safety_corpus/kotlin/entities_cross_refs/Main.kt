// SAFE: entity list where entities refer to each other. Each tick every
// living entity damages its target and retargets when the target dies.
class Entity(val id: Int, var hp: Int, var attack: Int) {
    lateinit var target: Entity
}

fun main() {
    val n = 6
    val entities = List(n) { Entity(it, 40 + it * 9, 5 + (it * 4) % 7) }
    for (i in 0 until n) {
        entities[i].target = entities[(i + 2) % n]
    }
    var kills = 0
    for (tick in 0 until 12) {
        for (e in entities) {
            if (e.hp > 0 && e.target.hp > 0) {
                e.target.hp -= e.attack
                if (e.target.hp <= 0) {
                    kills += 1
                    e.attack += 2
                    e.target = e.target.target
                }
            }
        }
    }
    var total = 0
    for (e in entities) {
        total += (e.hp + 100) * (e.id + 1) + e.target.id
    }
    println("checksum=${total * 100 + kills}")
}
