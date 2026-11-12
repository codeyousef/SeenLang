// SAFE (workaround): tree with parent pointers using Rc<RefCell<..>> for
// children and Weak for the parent link.
use std::cell::RefCell;
use std::rc::{Rc, Weak};

struct TNode {
    value: i64,
    sum: i64,
    parent: Option<Weak<RefCell<TNode>>>,
    children: Vec<Rc<RefCell<TNode>>>,
}

fn parent_of(node: &Rc<RefCell<TNode>>) -> Option<Rc<RefCell<TNode>>> {
    match &node.borrow().parent {
        Some(weak) => weak.upgrade(),
        None => None,
    }
}

fn depth(node: &Rc<RefCell<TNode>>) -> i64 {
    let mut d = 0;
    let mut p = parent_of(node);
    while let Some(up) = p {
        d += 1;
        p = parent_of(&up);
    }
    d
}

fn main() {
    let n: usize = 10;
    let mut nodes: Vec<Rc<RefCell<TNode>>> = Vec::new();
    for i in 0..n {
        let v = i as i64;
        nodes.push(Rc::new(RefCell::new(TNode { value: v * v + 1, sum: 0, parent: None, children: Vec::new() })));
    }
    for i in 1..n {
        let parent = Rc::clone(&nodes[(i - 1) / 2]);
        let child = Rc::clone(&nodes[i]);
        child.borrow_mut().parent = Some(Rc::downgrade(&parent));
        parent.borrow_mut().children.push(child);
    }

    let mut depths = 0;
    for i in 0..n {
        depths += depth(&nodes[i]) * (i as i64 + 1);
    }
    // Every node adds its value to all of its ancestors.
    for node in &nodes {
        let value = node.borrow().value;
        let mut p = parent_of(node);
        while let Some(up) = p {
            up.borrow_mut().sum += value;
            p = parent_of(&up);
        }
    }
    let root = nodes[0].borrow();
    let mut kids = 0;
    for c in &root.children {
        kids += c.borrow().sum;
    }
    println!("checksum={}", depths * 1000000 + root.sum * 1000 + kids);
}
