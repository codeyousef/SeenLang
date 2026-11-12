// SAFE: a cache hands out references to its entries and stays insertable
// while those references are held.
struct Blob {
    key: i64,
    size: i64,
    hits: i64,
}

struct Cache {
    entries: Vec<Blob>,
}

impl Cache {
    fn get_or_create(&mut self, key: i64) -> &mut Blob {
        for e in self.entries.iter_mut() {
            if e.key == key {
                e.hits += 1;
                return e;
            }
        }
        self.entries.push(Blob { key, size: key * 16 + 8, hits: 1 });
        self.entries.last_mut().unwrap()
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
        first.size = first.size + b.size % 5;
    }
    second.hits = second.hits + cache.get_or_create(1).hits;
    first.hits = first.hits + cache.get_or_create(2).hits;
    let mut total = 0;
    for e in &cache.entries {
        total += e.hits * e.key + e.size % 3;
    }
    println!("checksum={}", total * 1000 + first.size % 1000);
}
