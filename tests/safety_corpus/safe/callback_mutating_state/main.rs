// SAFE: callbacks that mutate shared state. Two closures update the same
// running statistics while a driver loop invokes them.
fn drive(values: &Vec<i64>, item: &mut dyn FnMut(i64), reset: &mut dyn FnMut(i64)) -> i64 {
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
    let mut total = 0;
    let mut count = 0;
    let mut resets = 0;
    let mut on_item = |x: i64| {
        total += x;
        count += 1;
    };
    let mut on_reset = |_x: i64| {
        total = 0;
        resets += 1;
    };
    let calls = drive(&values, &mut on_item, &mut on_reset);
    // The state is read here while both callbacks are still usable.
    let mid = total;
    on_item(1000);
    println!("checksum={}", (total + mid) * 10000 + count * 100 + resets * 10 + calls % 10);
}
