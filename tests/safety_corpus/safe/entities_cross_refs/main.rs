// SAFE: entity list where entities refer to each other. Each tick every
// living entity damages its target and retargets when the target dies.
struct Entity<'a> {
    id: i64,
    hp: i64,
    attack: i64,
    target: Option<&'a mut Entity<'a>>,
}

fn main() {
    let n: usize = 6;
    let mut entities: Vec<Entity> = Vec::new();
    for i in 0..n {
        let k = i as i64;
        entities.push(Entity { id: k, hp: 40 + k * 9, attack: 5 + (k * 4) % 7, target: None });
    }
    for i in 0..n {
        entities[i].target = Some(&mut entities[(i + 2) % n]);
    }

    let mut kills = 0;
    for _tick in 0..12 {
        for e in entities.iter_mut() {
            let target = e.target.as_mut().unwrap();
            if e.hp > 0 && target.hp > 0 {
                target.hp -= e.attack;
                if target.hp <= 0 {
                    kills += 1;
                    e.attack += 2;
                    e.target = target.target.take();
                }
            }
        }
    }
    let mut total = 0;
    for e in &entities {
        total += (e.hp + 100) * (e.id + 1) + e.target.as_ref().unwrap().id;
    }
    println!("checksum={}", total * 100 + kills);
}
