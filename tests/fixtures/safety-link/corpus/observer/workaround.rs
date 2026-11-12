// SAFE (workaround): subject and observers are Rc<RefCell<..>>, observers
// hold a Weak back-reference, and notification clones the observer list and
// releases the subject borrow before calling out, so that observers can
// borrow the subject mutably without a runtime BorrowMutError.
use std::cell::RefCell;
use std::rc::{Rc, Weak};

struct Subject {
    value: i64,
    alerts: i64,
    observers: Vec<Rc<RefCell<Observer>>>,
}

struct Observer {
    id: i64,
    threshold: i64,
    seen: i64,
    subject: Weak<RefCell<Subject>>,
}

fn set(subject: &Rc<RefCell<Subject>>, value: i64) -> i64 {
    subject.borrow_mut().value = value;
    let observers: Vec<Rc<RefCell<Observer>>> = subject.borrow().observers.clone();
    let mut notified = 0;
    for o in &observers {
        o.borrow_mut().on_change();
        notified += 1;
    }
    notified
}

impl Observer {
    fn on_change(&mut self) -> i64 {
        let subject = self.subject.upgrade().unwrap();
        let value = subject.borrow().value;
        self.seen += value;
        if value > self.threshold {
            subject.borrow_mut().alerts += self.id;
        }
        self.seen
    }
}

fn main() {
    let subject = Rc::new(RefCell::new(Subject { value: 0, alerts: 0, observers: Vec::new() }));
    for i in 1..=4 {
        let o = Observer { id: i, threshold: i * 10, seen: 0, subject: Rc::downgrade(&subject) };
        subject.borrow_mut().observers.push(Rc::new(RefCell::new(o)));
    }
    let mut notified = 0;
    for step in 0..12 {
        notified += set(&subject, (step * 17) % 50);
    }
    let mut total = 0;
    for o in &subject.borrow().observers {
        total += o.borrow().seen * o.borrow().id;
    }
    println!("checksum={}", total * 1000 + subject.borrow().alerts * 10 + notified % 10);
}
