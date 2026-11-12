// BUG: leak through a reference cycle: pairs of objects point at each other
// and nothing ever releases them.
use std::cell::RefCell;
use std::rc::Rc;

struct Peer {
    id: i64,
    other: RefCell<Option<Rc<Peer>>>,
}

fn main() {
    let mut checksum = 0;
    let mut round = 0;
    while round < 2000 {
        let a = Rc::new(Peer { id: round, other: RefCell::new(None) });
        let b = Rc::new(Peer { id: round + 1, other: RefCell::new(Some(Rc::clone(&a))) });
        *a.other.borrow_mut() = Some(Rc::clone(&b));
        checksum += a.other.borrow().as_ref().unwrap().id;
        round += 1;
    }
    println!("checksum={}", checksum);
}
