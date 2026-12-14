# Strings

## String

Strings in Seen are UTF-8 encoded, represented as `{len: Int, data: ptr}`.

### String Interpolation

```seen
let name = "World"
println("Hello, {name}!")
println("2 + 2 = {2 + 2}")
```

### Operators

```seen
let greeting = "Hello, " + "World!"     // concatenation
let equal = "abc" == "abc"              // equality
let notEqual = "abc" != "xyz"           // inequality
```

### Length

```seen
let s = "▁Seen"
let bytes = s.length()                       // UTF-8 byte length: 7
let codepoints = utf8CodepointLength(s)      // Unicode scalar count: 5
```

`s.length`, without parentheses, is the same value as `s.length()`.

### Byte and Code Point Indexes

Seen strings mix two index units. Most methods count UTF-8 bytes; `charAt()`
and `charCodeAt()` count code points. On ASCII text the two agree, so a mix-up
only shows on non-ASCII text such as `"é"`, `"مرحبا"` or `"😀"`.

| Counts UTF-8 bytes | Counts code points |
|--------------------|--------------------|
| `length()`/`len()`/`size()` | `charAt(i)` |
| `byteAt(i)` | `charCodeAt(i)` |
| `substring(start, end)` | `utf8CodepointLength(s)` |
| `indexOf(needle[, start])`, `lastIndexOf` | `substringByCodepoints(s, start, end)` |
| `count`, `startsWith`, `endsWith`, `contains` | `utf8ByteIndex(s, i)` (code point in, byte out) |
| `StringBuilder.length()`, `byteAt`, `appendSlice` | `split(s, "")` (one piece per code point) |
| | `reverse()` (reverses code points) |
| | `padStart`/`padEnd` widths |

Never run a byte index (one bounded by `length()`, or returned by `indexOf()`)
through `charAt()`. Past the code point count it is out of bounds: checked
builds stop with `PANIC: index out of bounds`; unchecked builds read 0. Before
that point it reads the wrong character.

- To scan for ASCII delimiters, digits or escapes, loop over bytes with
  `byteAt()`. Bytes of multi-byte characters are always 128 or above, so they
  never equal an ASCII byte, and `substring()` between ASCII positions keeps
  every character whole.
- To work on characters, keep every index in code points: bound the loop with
  `utf8CodepointLength()`, read with `charAt()` and slice with
  `substringByCodepoints()`. `charAt(i)` walks the string from the start, so a
  code point loop over a long string is quadratic; a byte loop is linear.
- To convert, use `utf8ByteIndex()`.

```seen
// Byte loop: split on ':' without breaking "é" or "😀".
var start = 0
var i = 0
while i < text.length() {
    if text.byteAt(i) == 58 {
        parts.push(text.substring(start, i))
        start = i + 1
    }
    i = i + 1
}
parts.push(text.substring(start, text.length()))
```

### Character Access

```seen
let ch = s.charAt(0)           // U+2581, codepoint index
let byte = s.byteAt(0)         // 0xE2, byte index
let marker = substringByCodepoints(s, 0, 1) // "▁"
```

### Methods

`length()`/`len()`/`size()`, `isEmpty()`, `charAt(i)`, `byteAt(i)`,
`charCodeAt(i)`, `substring(start, end)`, `indexOf(needle[, start])`,
`lastIndexOf(needle[, start])`, `count(needle)`, `contains`, `startsWith`,
`endsWith`, `split(delimiter)`, `replace(old, new)`, `trim()`,
`toUpperCase()`, `toLowerCase()`, `reverse()`, `repeat(times)` (`""` when
`times <= 0`), `toInt()`, `toFloat()`, `equals(other)` (as `==`), `clone()`
and `toString()`. `seen check` rejects any other method and a wrong argument
count.

### String Functions

Prefix, suffix, search, count, split, and replace helpers scan byte indexes
directly and allocate only the returned pieces or rebuilt result. Common
prefix/suffix and substring probes use runtime byte-search fast paths, including
a single-byte `memchr` path for delimiter-heavy workloads.

| Function | Signature | Description |
|----------|-----------|-------------|
| `split` | `(text: String, delimiter: String) r: Array<String>` | Split by delimiter |
| `trim` | `(text: String) r: String` | Remove leading/trailing whitespace |
| `startsWith` | `(text: String, prefix: String) r: Bool` | Check prefix |
| `endsWith` | `(text: String, suffix: String) r: Bool` | Check suffix |
| `contains` | `(text: String, needle: String) r: Bool` | Check substring |
| `indexOf` | `(text: String, needle: String, start: Int) r: Int` | Find first occurrence (-1 if not found) |

### Runtime String Functions

| Function | Signature | Description |
|----------|-----------|-------------|
| `seen_str_concat_ss` | `(a: String, b: String) r: String` | Concatenate |
| `seen_str_eq_ss` | `(a: String, b: String) r: Bool` | Equality |
| `seen_substring` | `(s: String, start: Int, end: Int) r: String` | Substring extraction |
| `seen_int_to_string` | `(n: Int) r: String` | Int to string |
| `seen_float_to_string` | `(f: Float) r: String` | Float to string |
| `seen_char_to_str` | `(c: Int) r: String` | Char code point to string |

### Stdlib String Functions

| Function | Signature | Description |
|----------|-----------|-------------|
| `String_toUpperCase` | `(s: String) r: String` | ASCII uppercase; other characters unchanged |
| `String_toLowerCase` | `(s: String) r: String` | ASCII lowercase; other characters unchanged |
| `String_toInt` | `(s: String) r: Int` | Parse as integer |
| `String_toFloat` | `(s: String) r: Float` | Parse as float |
| `String_reverse` | `(s: String) r: String` | Reverse the code points |
| `String_isEmpty` | `(s: String) r: Int` | Check if empty |
| `String_count` | `(s: String, needle: String) r: Int` | Count occurrences |
| `String_replace` | `(s: String, old: String, new: String) r: String` | Replace all occurrences |
| `String_fromCharCode` | `(code: Int) r: String` | Create from Unicode code point |
| `utf8CodepointLength` | `(s: String) r: Int` | Count Unicode codepoints explicitly |
| `utf8ByteIndex` | `(s: String, codepointIndex: Int) r: Int` | Convert a codepoint index to a byte offset |
| `substringByCodepoints` | `(s: String, start: Int, end: Int) r: String` | Slice by codepoint indexes without truncating UTF-8 |

### Extended String Functions (seen_std/src/str/)

| Function | Signature | Description |
|----------|-----------|-------------|
| `trimStart` | `(s: String) r: String` | Trim leading whitespace |
| `trimEnd` | `(s: String) r: String` | Trim trailing whitespace |
| `lastIndexOf` | `(s: String, needle: String) r: Int` | Last occurrence |
| `lines` | `(s: String, dropEmpty: Bool = false) r: Array<String>` | Linear byte-indexed split over LF, CR, or CRLF while preserving UTF-8 and trailing empty lines |
| `splitWhitespace` | `(s: String) r: Array<String>` | Split on whitespace |
| `words` | `(s: String) r: Array<String>` | Split into words |
| `replaceFirst` | `(s: String, old: String, new: String) r: String` | Replace first occurrence |
| `removePrefix` | `(s: String, prefix: String) r: String` | Remove prefix if present |
| `removeSuffix` | `(s: String, suffix: String) r: String` | Remove suffix if present |
| `ensurePrefix` | `(s: String, prefix: String) r: String` | Add prefix if missing |
| `ensureSuffix` | `(s: String, suffix: String) r: String` | Add suffix if missing |
| `padStart` | `(s: String, len: Int, ch: Char) r: String` | Pad start to `len` code points |
| `padEnd` | `(s: String, len: Int, ch: Char) r: String` | Pad end to `len` code points |
| `repeat` | `(s: String, n: Int) r: String` | Repeat N times |
| `join` | `(arr: Array<String>, sep: String) r: String` | Join with separator |

## StringBuilder

One contiguous, growable byte buffer with amortized doubling. Numbers are
formatted straight into the buffer, `clear()` keeps the capacity (a builder
reused in a loop stops allocating once it has reached its working size), and
`view()`, `byteAt()` and `setByteAt()` read and write the bytes without copying.
`toString()` returns an independent copy.

```seen
import str.string.{StringBuilder}
```

`view()` borrows the builder. The reference check enforces this at compile
time:

- A view may be read, printed, compared and passed to functions while the
  builder is unchanged.
- Changing the builder while the view is still used later is
  `E_BORROW_CONFLICT`. Once the view's last use is past, the builder may
  change again.
- Storing the view in a field or returning it is `E_BORROW_ESCAPES`, because
  it would outlive the builder. Call `toString()` to get an owned copy to
  keep.

```seen
let sb = StringBuilder.new()
sb.append("hello")
let v: String = sb.view()
let len = v.length()          // last use of v
sb.append(" world")           // fine: v is no longer used
let kept = sb.toString()      // an owned copy that can be stored or returned
```

Import the class to use the full method list below; without the import only
`new`, `append`, `appendInt`, `appendFloat`, `appendChar`, `clear`, `length`,
`toString` and `writeToFile` are available.

### Constructor

```seen
let sb = StringBuilder.new()
```

### Methods

| Method | Return | Description |
|--------|--------|-------------|
| `append(text: String)` | `Void` | Append string |
| `tryAppend(text: String)` | `Result<Unit, AllocError>` | Append after checking the current memory budget |
| `appendChar(ch: Char)` | `Void` | Append character |
| `appendLine(text: String)` | `Void` | Append string + newline |
| `appendAll(values: Array<String>)` | `Void` | Append all strings |
| `appendInt(n: Int)` | `Void` | Append a decimal integer, formatted in place |
| `appendFloat(x: Float)` | `Void` | Append a float with six fractional digits, formatted in place |
| `appendSlice(text: String, start: Int, end: Int)` | `Void` | Append `text[start, end)` without creating the substring |
| `appendByte(value: Int)` | `Void` | Append one byte |
| `clear()` | `Void` | Drop the contents, keep the capacity |
| `truncate(newLength: Int)` | `Void` | Shorten the contents, keep the capacity |
| `capacity()` | `Int` | Bytes the builder holds before it grows |
| `reserve(additional: Int)` | `Void` | Make room for `additional` more bytes |
| `shrinkToFit()` | `Void` | Return unused capacity |
| `view()` | `String` | The contents without a copy, borrowed from the builder (see below) |
| `byteAt(index: Int)` | `Int` | Read one byte (index below `length()`) |
| `setByteAt(index: Int, value: Int)` | `Void` | Overwrite one byte in place |
| `containsText(needle: String)` | `Bool` | Substring search over the contents |
| `indexOfText(needle: String, start: Int)` | `Int` | Position of `needle` at or after `start`, or -1 |
| `isEmpty()` | `Bool` | Check if empty |
| `length()` | `Int` | Get total length |
| `toString()` | `String` | An independent copy of the contents |
| `tryToString()` | `Result<String, AllocError>` | Build after checking the current memory budget |
| `writeToFile(path: String)` | `Bool` | Write the contents to a file |
| `buildAndClear()` | `String` | Build string and clear builder |

### Example

```seen
let sb = StringBuilder.new()
sb.append("Hello")
sb.append(", ")
sb.append("World!")
let result = sb.toString()  // "Hello, World!"
```

## Character Functions

| Function | Signature | Description |
|----------|-----------|-------------|
| `Char_isDigit` | `(c: Int) r: Int` | Is digit [0-9] |
| `Char_isAlpha` | `(c: Int) r: Int` | Is alphabetic [A-Za-z] |
| `Char_isAlphanumeric` | `(c: Int) r: Int` | Is alphanumeric |
| `Char_isUpperCase` | `(c: Int) r: Int` | Is uppercase |
| `Char_isLowerCase` | `(c: Int) r: Int` | Is lowercase |
| `Char_isWhitespace` | `(c: Int) r: Int` | Is whitespace |
| `Char_toUpperCase` | `(c: Int) r: Int` | To uppercase |
| `Char_toLowerCase` | `(c: Int) r: Int` | To lowercase |
| `Char_toInt` | `(c: Int) r: Int` | Character to integer (identity) |
