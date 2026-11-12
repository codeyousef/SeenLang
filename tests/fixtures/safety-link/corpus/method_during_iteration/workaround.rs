// SAFE (workaround): iterate by index and copy the needed values out so no
// borrow of `items` is alive across the call to `record`.
struct Item {
    qty: i64,
    price: i64,
}

struct Inventory {
    items: Vec<Item>,
    total: i64,
    log: Vec<i64>,
}

impl Inventory {
    fn record(&mut self, amount: i64) -> i64 {
        self.total += amount;
        self.log.push(self.total);
        self.total
    }

    fn audit(&mut self) -> i64 {
        let mut n = 0;
        for i in 0..self.items.len() {
            let amount = self.items[i].qty * self.items[i].price;
            self.record(amount);
            self.items[i].qty -= 1;
            n += 1;
        }
        n
    }
}

fn main() {
    let mut inv = Inventory { items: Vec::new(), total: 0, log: Vec::new() };
    for i in 0..8 {
        inv.items.push(Item { qty: i + 2, price: 3 * i + 5 });
    }
    let mut audited = 0;
    for _round in 0..3 {
        audited += inv.audit();
    }
    let mut mix = 0;
    for entry in &inv.log {
        mix = (mix * 7 + entry) % 1000003;
    }
    println!("checksum={}", mix * 1000 + audited + inv.total % 100);
}
