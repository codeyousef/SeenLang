// BUG: a non-thread-safe value (Rc<RefCell<Vec>>) is handed to worker
// threads, which all push to it.
use std::cell::RefCell;
use std::rc::Rc;
use std::thread;

fn main() {
    let log = Rc::new(RefCell::new(Vec::new()));
    let mut workers = Vec::new();
    for w in 0..4 {
        let log = Rc::clone(&log);
        workers.push(thread::spawn(move || {
            for i in 0..50000 {
                log.borrow_mut().push(w * 50000 + i);
            }
        }));
    }
    for w in workers {
        w.join().unwrap();
    }
    println!("len={}", log.borrow().len());
}
