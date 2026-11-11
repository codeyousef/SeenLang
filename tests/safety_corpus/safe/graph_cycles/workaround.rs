// SAFE (workaround): graph with cycles, neighbours stored as indices into
// one node vector instead of references.
struct GNode {
    id: i64,
    weight: i64,
    visited: bool,
    edges: Vec<usize>,
}

fn main() {
    let n = 6;
    let mut nodes: Vec<GNode> = Vec::new();
    for i in 0..n {
        nodes.push(GNode { id: i as i64, weight: i as i64 + 1, visited: false, edges: Vec::new() });
    }
    for i in 0..n {
        nodes[i].edges.push((i + 1) % n);
        nodes[i].edges.push((i * 3 + 1) % n);
    }

    let mut order: i64 = 0;
    let mut stack: Vec<usize> = Vec::new();
    stack.push(0);
    while let Some(cur) = stack.pop() {
        if !nodes[cur].visited {
            nodes[cur].visited = true;
            order = (order * 31 + nodes[cur].id + 1) % 1000003;
            for k in 0..nodes[cur].edges.len() {
                let e = nodes[cur].edges[k];
                stack.push(e);
            }
        }
    }

    for i in 0..n {
        for k in 0..nodes[i].edges.len() {
            let e = nodes[i].edges[k];
            let w = nodes[i].weight;
            nodes[e].weight = nodes[e].weight + w;
        }
    }
    let mut total = 0;
    for node in &nodes {
        total += node.weight * (node.id + 1);
    }
    println!("checksum={}", order * 100000 + total);
}
