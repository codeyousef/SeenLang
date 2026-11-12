// SAFE: observer pattern. The subject holds its observers, every observer
// holds the subject, and observers update the subject while being notified.
struct Subject<'a> {
    value: i64,
    alerts: i64,
    observers: Vec<&'a mut Observer<'a>>,
}

struct Observer<'a> {
    id: i64,
    threshold: i64,
    seen: i64,
    subject: &'a mut Subject<'a>,
}

impl<'a> Subject<'a> {
    fn set(&mut self, value: i64) -> i64 {
        self.value = value;
        let mut notified = 0;
        for o in self.observers.iter_mut() {
            o.on_change();
            notified += 1;
        }
        notified
    }
}

impl<'a> Observer<'a> {
    fn on_change(&mut self) -> i64 {
        self.seen += self.subject.value;
        if self.subject.value > self.threshold {
            self.subject.alerts += self.id;
        }
        self.seen
    }
}

fn main() {
    let mut subject = Subject { value: 0, alerts: 0, observers: Vec::new() };
    let mut owned: Vec<Observer> = Vec::new();
    for i in 1..=4 {
        owned.push(Observer { id: i, threshold: i * 10, seen: 0, subject: &mut subject });
    }
    for o in owned.iter_mut() {
        subject.observers.push(o);
    }
    let mut notified = 0;
    for step in 0..12 {
        notified += subject.set((step * 17) % 50);
    }
    let mut total = 0;
    for o in &subject.observers {
        total += o.seen * o.id;
    }
    println!("checksum={}", total * 1000 + subject.alerts * 10 + notified % 10);
}
