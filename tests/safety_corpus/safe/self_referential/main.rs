// SAFE: self-referential struct. The cursor owns its words and also holds
// references to two of them (the current word and the longest word so far).
struct Word {
    text: String,
    hits: i64,
}

struct Cursor<'a> {
    words: Vec<Word>,
    index: usize,
    current: &'a mut Word,
    longest: &'a mut Word,
}

impl<'a> Cursor<'a> {
    fn advance(&mut self) -> bool {
        if self.index + 1 >= self.words.len() {
            return false;
        }
        self.index += 1;
        self.current = &mut self.words[self.index];
        self.current.hits += 1;
        if self.current.text.len() > self.longest.text.len() {
            self.longest = self.current;
        }
        true
    }
}

fn word(text: &str) -> Word {
    Word { text: text.to_string(), hits: 0 }
}

fn make_cursor<'a>() -> Cursor<'a> {
    let mut words = vec![word("a"), word("graph"), word("of"), word("references"), word("works")];
    let first = &mut words[0];
    first.hits = 1;
    Cursor { words: words, index: 0, current: first, longest: first }
}

fn main() {
    let mut cursor = make_cursor();
    let mut steps = 0;
    while cursor.advance() {
        steps += 1;
        // The owner keeps growing while references into it are held.
        cursor.words.push(word("x"));
        if steps >= 6 {
            break;
        }
    }
    cursor.longest.hits += 100;
    let mut total = 0;
    for i in 0..cursor.words.len() {
        total += cursor.words[i].hits * (i as i64 + 1);
    }
    println!(
        "checksum={}",
        total * 1000 + cursor.longest.text.len() as i64 * 10 + cursor.current.text.len() as i64
    );
}
