// SAFE (workaround): the shared state lives in Cells so both closures can
// capture it by shared reference.
use std::cell::Cell;

fn drive(values: &Vec<i64>, item: &dyn Fn(i64), reset: &dyn Fn(i64)) -> i64 {
    let mut calls = 0;
    for v in values {
        if *v < 0 {
            reset(*v);
        } else {
            item(*v);
        }
        calls += 1;
    }
    calls
}

fn main() {
    let mut values: Vec<i64> = Vec::new();
    for i in 0..30 {
        if i % 7 == 3 {
            values.push(-1);
        } else {
            values.push(i * 3 + 1);
        }
    }
    let total = Cell::new(0i64);
    let count = Cell::new(0i64);
    let resets = Cell::new(0i64);
    let on_item = |x: i64| {
        total.set(total.get() + x);
        count.set(count.get() + 1);
    };
    let on_reset = |_x: i64| {
        total.set(0);
        resets.set(resets.get() + 1);
    };
    let calls = drive(&values, &on_item, &on_reset);
    // The state is read here while both callbacks are still usable.
    let mid = total.get();
    on_item(1000);
    println!(
        "checksum={}",
        (total.get() + mid) * 10000 + count.get() * 100 + resets.get() * 10 + calls % 10
    );
}
