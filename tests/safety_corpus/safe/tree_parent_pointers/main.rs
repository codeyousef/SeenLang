// SAFE: tree whose nodes point at both their children and their parent.
struct TNode<'a> {
    value: i64,
    sum: i64,
    parent: Option<&'a mut TNode<'a>>,
    children: Vec<&'a TNode<'a>>,
}

fn depth(node: &TNode) -> i64 {
    let mut d = 0;
    let mut p = &node.parent;
    while let Some(up) = p {
        d += 1;
        p = &up.parent;
    }
    d
}

fn main() {
    let n: usize = 10;
    let mut nodes: Vec<TNode> = Vec::new();
    for i in 0..n {
        let v = i as i64;
        nodes.push(TNode { value: v * v + 1, sum: 0, parent: None, children: Vec::new() });
    }
    for i in 1..n {
        let parent = &mut nodes[(i - 1) / 2];
        let child = &mut nodes[i];
        parent.children.push(child);
        child.parent = Some(parent);
    }

    let mut depths = 0;
    for i in 0..n {
        depths += depth(&nodes[i]) * (i as i64 + 1);
    }
    // Every node adds its value to all of its ancestors.
    for node in nodes.iter_mut() {
        let value = node.value;
        let mut p = &mut node.parent;
        while let Some(up) = p {
            up.sum += value;
            p = &mut up.parent;
        }
    }
    let root = &nodes[0];
    let mut kids = 0;
    for c in &root.children {
        kids += c.sum;
    }
    println!("checksum={}", depths * 1000000 + root.sum * 1000 + kids);
}
