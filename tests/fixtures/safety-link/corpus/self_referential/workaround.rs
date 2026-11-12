// SAFE (workaround): the cursor stores indices into its own vector instead
// of references.
struct Word {
    text: String,
    hits: i64,
}

struct Cursor {
    words: Vec<Word>,
    index: usize,
    current: usize,
    longest: usize,
}

impl Cursor {
    fn advance(&mut self) -> bool {
        if self.index + 1 >= self.words.len() {
            return false;
        }
        self.index += 1;
        self.current = self.index;
        self.words[self.current].hits += 1;
        if self.words[self.current].text.len() > self.words[self.longest].text.len() {
            self.longest = self.current;
        }
        true
    }
}

fn word(text: &str) -> Word {
    Word { text: text.to_string(), hits: 0 }
}

fn make_cursor() -> Cursor {
    let mut words = vec![word("a"), word("graph"), word("of"), word("references"), word("works")];
    words[0].hits = 1;
    Cursor { words: words, index: 0, current: 0, longest: 0 }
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
    let longest = cursor.longest;
    cursor.words[longest].hits += 100;
    let mut total = 0;
    for i in 0..cursor.words.len() {
        total += cursor.words[i].hits * (i as i64 + 1);
    }
    println!(
        "checksum={}",
        total * 1000
            + cursor.words[cursor.longest].text.len() as i64 * 10
            + cursor.words[cursor.current].text.len() as i64
    );
}
