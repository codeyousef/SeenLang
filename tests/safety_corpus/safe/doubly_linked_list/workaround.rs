// SAFE (workaround): doubly linked list using Rc<RefCell<..>> forward links
// and Weak backward links.
use std::cell::RefCell;
use std::rc::{Rc, Weak};

type Link = Option<Rc<RefCell<DNode>>>;

struct DNode {
    value: i64,
    prev: Option<Weak<RefCell<DNode>>>,
    next: Link,
}

struct DList {
    head: Link,
    tail: Link,
    len: i64,
}

fn prev_of(node: &Rc<RefCell<DNode>>) -> Link {
    match &node.borrow().prev {
        Some(weak) => weak.upgrade(),
        None => None,
    }
}

impl DList {
    fn push_back(&mut self, value: i64) {
        let prev = self.tail.as_ref().map(Rc::downgrade);
        let node = Rc::new(RefCell::new(DNode { value, prev, next: None }));
        match &self.tail {
            None => self.head = Some(Rc::clone(&node)),
            Some(tail) => tail.borrow_mut().next = Some(Rc::clone(&node)),
        }
        self.tail = Some(node);
        self.len += 1;
    }

    fn unlink(&mut self, node: &Rc<RefCell<DNode>>) -> i64 {
        let prev = prev_of(node);
        let next = node.borrow().next.clone();
        match &prev {
            None => self.head = next.clone(),
            Some(p) => p.borrow_mut().next = next.clone(),
        }
        match &next {
            None => self.tail = prev.clone(),
            Some(n) => n.borrow_mut().prev = prev.as_ref().map(Rc::downgrade),
        }
        self.len -= 1;
        let value = node.borrow().value;
        value
    }
}

fn main() {
    let mut list = DList { head: None, tail: None, len: 0 };
    for i in 1..=9 {
        list.push_back(i);
    }
    let mut removed = 0;
    let mut cur = list.head.clone();
    while let Some(node) = cur {
        let next = node.borrow().next.clone();
        if node.borrow().value % 3 == 0 {
            removed += list.unlink(&node);
        }
        cur = next;
    }

    let mut forward = 0;
    let mut cur = list.head.clone();
    while let Some(node) = cur {
        forward = (forward * 10 + node.borrow().value) % 1000003;
        cur = node.borrow().next.clone();
    }
    let mut backward = 0;
    let mut cur = list.tail.clone();
    while let Some(node) = cur {
        backward = (backward * 10 + node.borrow().value) % 1000003;
        cur = prev_of(&node);
    }
    println!("checksum={}", forward * 1000003 + backward + removed * list.len);
}
