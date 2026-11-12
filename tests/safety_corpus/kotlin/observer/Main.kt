// SAFE: observer pattern. The subject holds its observers, every observer
// holds the subject, and observers update the subject while being notified.
class Subject(var value: Int = 0, var alerts: Int = 0) {
    val observers = mutableListOf<Observer>()

    fun set(value: Int): Int {
        this.value = value
        var notified = 0
        for (o in observers) {
            o.onChange()
            notified += 1
        }
        return notified
    }
}

class Observer(val id: Int, val threshold: Int, val subject: Subject) {
    var seen = 0

    fun onChange(): Int {
        seen += subject.value
        if (subject.value > threshold) {
            subject.alerts += id
        }
        return seen
    }
}

fun main() {
    val subject = Subject()
    for (i in 1..4) {
        subject.observers.add(Observer(i, i * 10, subject))
    }
    var notified = 0
    for (step in 0 until 12) {
        notified += subject.set((step * 17) % 50)
    }
    var total = 0
    for (o in subject.observers) {
        total += o.seen * o.id
    }
    println("checksum=${total * 1000 + subject.alerts * 10 + notified % 10}")
}
