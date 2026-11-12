// SAFE: doubly linked list with removal from the middle and traversal in
// both directions.
struct DNode {
    value: i64,
    prev: Option<Box<DNode>>,
    next: Option<Box<DNode>>,
}

struct DList {
    head: Option<Box<DNode>>,
    tail: Option<Box<DNode>>,
    len: i64,
}

impl DList {
    fn push_back(&mut self, value: i64) {
        let node = Box::new(DNode { value, prev: self.tail, next: None });
        match &mut self.tail {
            None => self.head = Some(node),
            Some(tail) => tail.next = Some(node),
        }
        self.tail = Some(node);
        self.len += 1;
    }

    fn unlink(&mut self, node: &mut DNode) -> i64 {
        match &mut node.prev {
            None => self.head = node.next,
            Some(prev) => prev.next = node.next,
        }
        match &mut node.next {
            None => self.tail = node.prev,
            Some(next) => next.prev = node.prev,
        }
        self.len -= 1;
        node.value
    }
}

fn main() {
    let mut list = DList { head: None, tail: None, len: 0 };
    for i in 1..=9 {
        list.push_back(i);
    }
    let mut removed = 0;
    let mut cur = &mut list.head;
    while let Some(node) = cur {
        if node.value % 3 == 0 {
            removed += list.unlink(node);
        }
        cur = &mut node.next;
    }

    let mut forward = 0;
    let mut cur = &list.head;
    while let Some(node) = cur {
        forward = (forward * 10 + node.value) % 1000003;
        cur = &node.next;
    }
    let mut backward = 0;
    let mut cur = &list.tail;
    while let Some(node) = cur {
        backward = (backward * 10 + node.value) % 1000003;
        cur = &node.prev;
    }
    println!("checksum={}", forward * 1000003 + backward + removed * list.len);
}
