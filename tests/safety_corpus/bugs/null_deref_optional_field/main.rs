// BUG: null dereference through an optional field: the list has two nodes
// and the code reads the third.
struct Node {
    v: i64,
    next: Option<Box<Node>>,
}

fn main() {
    let b = Node { v: 20, next: None };
    let a = Node { v: 10, next: Some(Box::new(b)) };
    let second = a.next.as_ref().unwrap().v;
    let third = a.next.as_ref().unwrap().next.as_ref().unwrap().v;
    println!("second={} third={}", second, third);
}
