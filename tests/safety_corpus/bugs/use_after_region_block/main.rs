// BUG: use of a value after its region/scope ended: a reference to an object
// created inside a block escapes and is read after the block.
struct Sample {
    v: i64,
}

fn main() {
    let mut kept: Vec<&Sample> = Vec::new();
    {
        let s = Sample { v: 42 };
        kept.push(&s);
    }
    let filler = Sample { v: 777 };
    println!("kept={} filler={}", kept[0].v, filler.v);
}
