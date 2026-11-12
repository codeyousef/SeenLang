// SAFE (workaround): entries are reference counted with interior mutability
// so handles stay valid while the cache keeps growing.
use std::cell::RefCell;
use std::rc::Rc;

struct Blob {
    key: i64,
    size: i64,
    hits: i64,
}

struct Cache {
    entries: Vec<Rc<RefCell<Blob>>>,
}

impl Cache {
    fn get_or_create(&mut self, key: i64) -> Rc<RefCell<Blob>> {
        for e in &self.entries {
            if e.borrow().key == key {
                e.borrow_mut().hits += 1;
                return Rc::clone(e);
            }
        }
        let blob = Rc::new(RefCell::new(Blob { key, size: key * 16 + 8, hits: 1 }));
        self.entries.push(Rc::clone(&blob));
        blob
    }
}

fn main() {
    let mut cache = Cache { entries: Vec::new() };
    let first = cache.get_or_create(1);
    let second = cache.get_or_create(2);
    // Insert enough new entries to reallocate the cache's storage several
    // times while `first` and `second` are still held.
    for k in 3..200 {
        let b = cache.get_or_create(k);
        let extra = b.borrow().size % 5;
        first.borrow_mut().size += extra;
    }
    let hits1 = cache.get_or_create(1).borrow().hits;
    second.borrow_mut().hits += hits1;
    let hits2 = cache.get_or_create(2).borrow().hits;
    first.borrow_mut().hits += hits2;
    let mut total = 0;
    for e in &cache.entries {
        let e = e.borrow();
        total += e.hits * e.key + e.size % 3;
    }
    println!("checksum={}", total * 1000 + first.borrow().size % 1000);
}
