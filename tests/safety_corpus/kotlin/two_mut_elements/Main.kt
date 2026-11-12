// SAFE: two mutable elements of one array are updated together.
class Account(val id: Int, var balance: Int)

fun transfer(from: Account, to: Account, amount: Int): Boolean {
    if (from.balance < amount) {
        return false
    }
    from.balance -= amount
    to.balance += amount
    return true
}

fun main() {
    val accounts = List(5) { Account(it, 100 * (it + 1)) }
    var ok = 0
    for (round in 0 until 20) {
        val a = round % 5
        val b = (round * 2 + 1) % 5
        if (a != b) {
            if (transfer(accounts[a], accounts[b], 35 + round * 7)) {
                ok += 1
            }
        }
    }
    var total = 0
    for (acct in accounts) {
        total += acct.balance * (acct.id + 1)
    }
    println("checksum=${total * 100 + ok}")
}
