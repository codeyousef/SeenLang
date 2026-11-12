// SAFE (workaround): entities refer to each other by index, and every access
// goes back through the owning vector.
struct Entity {
    id: i64,
    hp: i64,
    attack: i64,
    target: usize,
}

fn main() {
    let n: usize = 6;
    let mut entities: Vec<Entity> = Vec::new();
    for i in 0..n {
        let k = i as i64;
        entities.push(Entity { id: k, hp: 40 + k * 9, attack: 5 + (k * 4) % 7, target: 0 });
    }
    for i in 0..n {
        entities[i].target = (i + 2) % n;
    }

    let mut kills = 0;
    for _tick in 0..12 {
        for i in 0..n {
            let t = entities[i].target;
            if entities[i].hp > 0 && entities[t].hp > 0 {
                let attack = entities[i].attack;
                entities[t].hp -= attack;
                if entities[t].hp <= 0 {
                    kills += 1;
                    entities[i].attack += 2;
                    entities[i].target = entities[t].target;
                }
            }
        }
    }
    let mut total = 0;
    for e in &entities {
        total += (e.hp + 100) * (e.id + 1) + entities[e.target].id;
    }
    println!("checksum={}", total * 100 + kills);
}
