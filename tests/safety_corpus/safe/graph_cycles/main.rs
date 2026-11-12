// SAFE: graph with cycles. Nodes hold direct references to their neighbours
// (including back edges and a self loop) and are mutated through them.
struct GNode<'a> {
    id: i64,
    weight: i64,
    visited: bool,
    edges: Vec<&'a mut GNode<'a>>,
}

fn main() {
    let n = 6;
    let mut nodes: Vec<GNode> = Vec::new();
    for i in 0..n {
        nodes.push(GNode { id: i as i64, weight: i as i64 + 1, visited: false, edges: Vec::new() });
    }
    for i in 0..n {
        let a = &mut nodes[(i + 1) % n];
        let b = &mut nodes[(i * 3 + 1) % n];
        nodes[i].edges.push(a);
        nodes[i].edges.push(b);
    }

    let mut order: i64 = 0;
    let mut stack: Vec<&mut GNode> = Vec::new();
    stack.push(&mut nodes[0]);
    while let Some(cur) = stack.pop() {
        if !cur.visited {
            cur.visited = true;
            order = (order * 31 + cur.id + 1) % 1000003;
            for e in cur.edges.iter_mut() {
                stack.push(e);
            }
        }
    }

    for node in nodes.iter_mut() {
        for e in node.edges.iter_mut() {
            e.weight = e.weight + node.weight;
        }
    }
    let mut total = 0;
    for node in &nodes {
        total += node.weight * (node.id + 1);
    }
    println!("checksum={}", order * 100000 + total);
}
