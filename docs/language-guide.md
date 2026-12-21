# Language Guide

This is the reference for Seen's syntax and semantics.

## Comments

Seen supports `//` line comments and block comments delimited by standalone `///` lines:

```seen
// Single-line comment

///
Anything between standalone delimiter lines is ignored by the lexer.
Use this for longer notes without prefixing every line.
///
```

`/// text` is still treated as a line comment; block delimiters must be the only non-whitespace text on the line.

## Variables

### Immutable (`let`)

```seen
let name = "Alice"
let age = 30
let pi = 3.14159
```

### Mutable (`var`)

```seen
var count = 0
count = count + 1
```

### Declared without an initializer

```seen
var total: Int
total = 4
println(total.toString())
```

A local declared without an initializer must be assigned on every path before
it is read; reading it where some path leaves it unassigned is a compile error
(`E_UNINITIALIZED_READ`). The analysis follows `if`/`else`, loops (a `while`
body may run zero times; `while true` continues only through `break`), early
`return`/`throw`/`break`/`continue`, `try`/`catch`, and the short-circuit
operators (an assignment on the right of `and`/`or` may not happen).

`val` appears in the language packs but is not an active keyword. Use `let`
for immutable bindings.

### Constants and statics

```seen
const PI = 3.14159265
var instanceCount = 0          // a module-level variable

class Limits {
    static let Max: Int = 64   // read as Limits.Max
}
```

Static fields are constants; mutable state shared by a program belongs in a
module-level `var`.

## Type Annotations

Types can be explicit or inferred:

```seen
let x: Int = 42
let y: Float = 3.14
let s: String = "hello"
let b: Bool = true
let c: Char = 'A'
```

### Built-in Types

| Type | Description |
|------|-------------|
| `Int` | 64-bit signed integer |
| `Float` | 64-bit floating point |
| `Bool` | Boolean (true/false) |
| `String` | UTF-8 string |
| `Char` | Unicode code point |
| `Void` | No value |
| `Never` | Function never returns |

### Mixing number types

A number converts by itself where another number type is expected, as `as`
would convert it; only a float never becomes an integer without `as`:

```seen
let small: Int32 = 7
let exact: Float = small       // 7.0
let back = exact as Int32
```

An operator on two number types works in the wider one: `Float`, then
`Float32`, then the integer with more bits. A literal takes the type of the
number beside it, so `small + 1` stays an `Int32`.

## Functions

### Basic function

```seen
fun greet(name: String) r: String {
    return "Hello, {name}!"
}
```

The `r:` syntax specifies the return type.

### Void functions (no return)

```seen
fun logMessage(msg: String) {
    println(msg)
}
```

### Single-expression functions

A body that is one expression can follow `=` (as in Kotlin) or `=>`. It
means `{ return <expression> }`, works for top-level functions, methods and
static methods, and the result type may be omitted for top-level functions:

```seen
fun double(x: Int) r: Int = x * 2
fun triple(x: Int) = x * 3
fun label(x: Int) r: String => "v{x}"

class Rect(let w: Int, let h: Int) {
    fun area() r: Int = this.w * this.h
}
```

### Multiple parameters

```seen
fun add(a: Int, b: Int) r: Int {
    return a + b
}
```

### Default parameters

Trailing literal defaults are supported:

```seen
fun add(a: Int, b: Int = 10) r: Int {
    return a + b
}

let total = add(5)
```

A call passes every parameter that has no default, positionally or by name
(`add(b: 1, a: 2)`), and nothing more; otherwise it is `E_CALL_ARITY`, which
names the missing parameters. The receiver of a method call is not an
argument; a trailing lambda (below) is the last one.
Each argument must also be of its parameter's type (`E_ARGUMENT_TYPE`): a
number, `Bool`, `String` or class value cannot stand for another of these,
and a class argument must be the parameter's class or a subclass of it.
Integer literals convert to sized integers, and a value or `null` may be
passed for a nullable parameter. Named arguments are judged against the
parameter they name, constructor arguments against the fields they
initialize, and the arguments of a function value against its type. A
function parameter takes a function or a lambda with exactly its parameters.
The same rule holds wherever else a value meets a declared type (a `return`,
an annotated `let`/`var`, an assignment, a field); there it is `E_VALUE_TYPE`,
except that a number may flow into a `Bool` and means `value != 0`.
An enum is only its own type, not a number or another enum, and the type
arguments of a generic type must be the same: an `Array<Int>` is not an
`Array<Float>` or an `Array<Int?>`.

### Trailing lambdas

As in Kotlin, a block written after a call's closing parenthesis is a lambda
passed as the call's last argument, and a call that passes only a lambda
may leave out the parentheses:

```seen
fun apply(x: Int, f: (Int) -> Int) r: Int = f(x)
fun run(f: () -> Int) r: Int = f()
fun combine(a: Int, b: Int, f: (Int, Int) -> Int) r: Int = f(a, b)

let a = apply(3) { v -> v + 1 }        // apply(3, |v| v + 1)
let b = run { 5 }                      // run(|| 5)
let c = apply(4) { it * 2 }            // one parameter, named `it`
let d = combine(2, 3) { x, y -> x * y }
let e = run {
    let base = 40
    base + 2
}
let f = box.map { it + 1 }             // a method: box.map(|it| it + 1)
```

Parameters come before `->`; a block without that header takes one
parameter named `it` when its body names `it`, and none otherwise. The body
is a block whose last expression is the value, as for `|x| { ... }`.

The lambda is passed as the callee's last parameter, which must take a
function: `E_CALL_ARITY` reports a lambda given to a function whose last
parameter is a value or that has no parameters, and `E_ARGUMENT_TYPE` a
lambda whose parameter count differs from the function type's. After named
arguments the lambda still goes to the last parameter
(`scaled(x: 4, factor: 3) { it + 1 }`), and for a function of the same
module defaulted parameters before it take their defaults
(`scaled(4) { it + 1 }`); a method or imported function needs those
parameters written. Trailing lambdas work for free functions, methods,
extensions, static factories and constructors (`Adder(3) { v -> v * 7 }`).

Generic functions take them too. A function parameter over the type
parameters is instantiated with them, so the lambda's parameters take the
types the other arguments bind, and a lambda whose value is its whole body
binds the type parameters only its result determines:

```seen
fun mapAll<T, R>(items: Array<T>, f: (T) -> R) r: Array<R> {
    let out = Array<R>()
    for item in items { out.push(f(item)) }
    return out
}

let lengths = mapAll(["a", "bb"]) { s -> s.length() }   // Array<Int>
let labels = mapAll<Int, String>([1, 2]) { n ->
    let text = n.toString()
    "n" + text
}
```

A generic method of a generic class cannot take a function over its own type
parameters yet; see [Known Limitations](known-limitations.md).

The `{` after the head of `if`, `while`, `for`, `match` and similar
statements opens the statement's body, so `if ready(x) { ... }` is not a
call with a lambda. Inside parentheses a block after a call is a lambda
again: `if positive(apply(1) { it - 1 }) { ... }`. `Name { field: v }` (and
an empty `Name {}`) stays a struct literal. Inside a facade component body a
block without a `->` header is a UI slot block.

## Facade Components

Facade component functions use the contextual `component` form. Inside a
component body, `state`, `computed`, and `uiEffect` declare UI-local state,
derived values, and explicit side-effect blocks:

```seen
component Counter(title: String) {
    state count: Int = 0
    computed label: String = title + ": " + count.toString()

    uiEffect {
        println(label)
    }
}
```

Component calls support named arguments and trailing or named slot blocks for
declarative APIs. Dynamic child lists should provide stable keys so frontend and
editor diagnostics can catch missing or duplicate child identity.

## Control Flow

### if / else

```seen
if x > 0 {
    println("positive")
} else {
    println("non-positive")
}
```

### if as expression

```seen
let result = if x > 0 { "positive" } else { "non-positive" }
```

### while loop

```seen
var i = 0
while i < 10 {
    println("{i}")
    i = i + 1
}
```

### for-in loop

```seen
for item in items {
    println("{item}")
}
```

A class can be looped over too: `iter()` returns an object with
`hasNext() r: Bool` and `next() r: T`, and the loop variable is each `T`.

### Range-based for

```seen
for i in 0..10 {
    println("{i}")  // 0 through 9
}

for i in -3..3 {
    println("{i}")  // -3 through 2; six iterations
}
```

Integer ranges have a signed start and an exclusive upper bound. Literal,
constant-folded and runtime bounds have the same termination behavior, including
nested ranges crossing zero. A start at or above the upper bound produces an
empty range. Range advancement uses signed `Int` semantics; crossing `-1` to `0`
is valid.

### loop (infinite)

```seen
loop {
    let input = readLine()
    if input == "quit" {
        break
    }
}
```

### break and continue

`break` exits the innermost loop. `continue` skips the rest of its current
iteration: ranges, arrays, and strings advance exactly once before the next
condition check. Nested loops preserve the enclosing loop's control targets.
For `while`, `continue` rechecks the condition; any manual update must occur
before the `continue` branch.

```seen
for i in 0..100 {
    if i == 50 { break }
    if i % 2 == 0 { continue }
    println("{i}")
}
```

## Pattern Matching

### when expression

`when` takes Kotlin's forms. With a subject, the subject is evaluated once
and each arm lists one or more conditions, separated by commas; the first arm
with a matching condition is taken:

```seen
fun describe(x: Int, limit: Int) r: String {
    return when (x) {
        0 -> "zero"
        1, 2 -> "one or two"          // several values
        limit -> "at the limit"       // any expression: x == limit
        limit * 2 -> "twice"
        in 3..10 -> "small"           // x in 3..10 (`..` excludes the end)
        !in 0..1000 -> "out of range"
        else -> "other"
    }
}
```

The parentheses around the subject are optional (`when x { ... }`). A
condition is:

- a value: any expression, compared with the subject by the `==` operator's
  equality (String content, Kotlin's nullable rule, data structs field by
  field, a declared `operator==`). A literal, negative numbers included
  (`-0x10`), a String, a Char, a Float, `true`/`false` and `null` are values
  too. A nullable subject matches a value only when it holds an equal one,
  and `null` only when it holds none;
- `in r` / `!in r`: membership in an array or a `lo..hi` range;
- `is Variant` / `!is Variant` on an enum subject, also written `Variant`
  or `Enum.Variant`; `is Variant(a, b)` binds the variant's fields;
- `is T` / `!is T` on any other subject. Seen keeps no run-time class
  information, so `is T` can only test that a `T?` subject holds a value
  (T is its payload) or the subject's own static type; any other `is` test
  is `E_WHEN_IS_UNCHECKABLE`;
- `else` or `_`: every value (alone in its arm).

`Owner.Name` with a capitalized owner, and a bare capitalized `Name` that is
not all upper case (`North`), is an enum variant when Name is one, and
otherwise the value it names (`Limits.Max ->` compares with that constant,
and `Threshold ->` with a local `Threshold`, which the arm reads: a moved or
exclusively borrowed local is rejected there as anywhere else). Every other
name is a value, as in Kotlin: `limit ->` and `MAX ->` compare with `limit`
and `MAX`.

The subject may be bound to a name, Kotlin's `when (val x = ...)` written
with the binding keywords `let` or `var` (`when (let x: T = ...)` with a
type). The name is the subject's value in the arms' conditions, guards and
values, and is not visible after the `when`; the subject is still evaluated
once, where the `when` is:

```seen
fun label(n: Int) r: String {
    return when (let doubled = n * 2) {
        0 -> "zero"
        in 1..9 -> "small " + doubled.toString()
        else -> "large " + doubled.toString()
    }
}
```

A bound `when` is a statement, a `let`/`var` initializer, an assigned value
or a returned value; written inside an operand, an argument or a condition
it is `E_WHEN_SUBJECT_BINDING` (bind the value with `let` before that
statement instead).

`when` without a subject takes Bool conditions, like an `if`/`else if`
chain; commas mean "or":

```seen
fun classify(n: Int) r: String {
    return when {
        n < 0 -> "negative"
        n == 0 -> "zero"
        n < 10, n == 100 -> "small"
        else -> "large"
    }
}
```

An arm may add a guard, `1, 2 if enabled -> ...`; the arm is taken when one
of its conditions matches and the guard holds. Conditions and guards must be
Bool (`E_WHEN_CONDITION_NOT_BOOL`).

Smart casts follow the arms, as in the branches of `if`: in an `is T` arm on
a `T?` local or field subject, and in every arm after an unguarded `null ->`
arm, the subject reads as T; a null test in a condition or guard
(`when { b != null -> b.v }`) narrows in that arm's value, and after a
subject-less arm `x == null ->` the later arms read x as its payload.

```seen
fun size(s: String?) r: Int {
    return when (s) {
        null -> 0
        "", " " -> 1
        is String -> s.length()
    }
}
```

A `when` whose value is used (`let`, `return`, an argument, an operand)
must cover every case, or it is `E_WHEN_NOT_EXHAUSTIVE`: it needs an
unguarded `else`/`_` arm, or `true` and `false` arms on a Bool subject, or
`is T` on a subject of type T (plus `null` for a `T?`); an enum subject needs
every variant (`E008`). A `when` used as a statement needs no `else`.

`=>` may replace `->`. An arm pattern that is none of these forms is a
compile error (`E_PATTERN_UNSUPPORTED`), and so is `else`, `_` or a
destructuring `is Name(...)` listed with other conditions. All forms are
written with the keywords of the source's language pack (`when`, `else`,
`in`, `is`, `not`, `null`); `!` is `not`.

### match on enums

```seen
match direction {
    is Direction.North -> println("north")
    is Direction.South -> println("south")
    else -> println("horizontal")
}
```

## Classes

### Basic class

```seen
class Point {
    var x: Float
    var y: Float

    static fun new(x: Float, y: Float) r: Point {
        return Point { x: x, y: y }
    }

    fun distanceTo(other: Point) r: Float {
        let dx = this.x - other.x
        let dy = this.y - other.y
        return sqrt(dx * dx + dy * dy)
    }
}
```

Inside a class, an unqualified call `name(args)` means the class's own method
`name`, also when a function of that name exists elsewhere. A call with more
arguments than the method takes means the function. A class may be called
`List` or `Array`, but not `Int`, `String` or another scalar type name
(`E_RESERVED_TYPE_NAME`).

### Class headers (primary constructors)

Fields can be declared in the class header, one line instead of one line per
field. `let` fields are immutable, `var` fields mutable; a bare `name: Type`
behaves like a bare body field. The body is optional:

```seen
class Point(let x: Float, var y: Float)

class Config(let name: String, let retries: Int = 3, var tags: Array<String> = Array<String>()) {
    var hits: Int = 0              // body fields can have defaults too

    fun describe() r: String = "{this.name} x{this.retries}"
}
```

Header fields come first in field order, then body fields. Declaring the same
field in the header and the body is `E_DUPLICATE_FIELD`. `struct` and
`data struct` accept the same header (`data struct Color(r: Int, g: Int, b: Int = 255)`).

### Construction

A class is built with named fields or with positional arguments in field
order. Both forms work for every class, with or without a header:

```seen
let a = Point{x: 1.0, y: 2.0}      // named, any order
let b = Point(1.0, 2.0)            // positional, field order
let c = Config("svc")              // trailing fields take their defaults
let d = Config{name: "db", hits: 5}
```

A default value is any expression. It is evaluated in the module that
declares the class, each time an object is built without that field, and
never when the field is given. A default may read the fields declared before
it (Kotlin's rule):

```seen
class Rect(let w: Int, let h: Int = w, let area: Int = w * h)
let r = Rect(3)                    // h = 3, area = 9
```

Positional arguments fill fields from the left; named arguments may follow
them and fill any field, in any order, with defaults filling the rest:

```seen
let a = Rect(4, area: 1)           // h takes its default (4)
let b = Rect(h: 6, w: 2)
```

Using a later field in a default is `E_DEFAULT_FIELD_ORDER`.

Every field that has no default and is not nullable must be given, including
fields inherited from a parent class (they come first in positional order,
and the parent's defaults apply); otherwise construction is
`E_MISSING_FIELD`, naming the field. A nullable
field (`var note: String?`) that is left out starts as `null`. Other
construction errors: `E_UNKNOWN_FIELD` (a name that is not a field),
`E_DUPLICATE_ARGUMENT` (a field given twice), `E_CONSTRUCTOR_ARGUMENT`
(positional after named, or too many arguments).

### Factory functions

`static fun new(...)` remains a convention for constructors that do more than
store fields:

```seen
let p = Point.new(3.0, 4.0)
```

### `this` keyword

Instance methods access fields via `this`:

```seen
fun getX() r: Float {
    return this.x
}
```

### Inheritance

```seen
class Shape {
    var name: String

    fun describe() r: String {
        return "Shape: {this.name}"
    }
}

class Circle extends Shape {
    var radius: Float

    fun area() r: Float {
        return 3.14159 * this.radius * this.radius
    }

    override fun describe() r: String {
        return super.describe() + ", radius {this.radius}"
    }
}
```

A method that replaces a superclass's method is marked `override`
(`E_OVERRIDE` otherwise). A call runs the method of the object's own class,
also through a variable of the superclass type:

```seen
let shape: Shape = Circle{name: "c", radius: 2.0}
println(shape.describe())     // Circle's describe
```

`super.describe()` runs the superclass's method.

### Sealed classes

`sealed` restricts subclassing to the same compilation/package boundary used by
the compiler's type checks:

```seen
sealed class Expr {
}
```

## Structs

### Data struct (value type)

```seen
data struct Color(r: Int, g: Int, b: Int)
```

This is a compact value type declaration. The header accepts `let`/`var`,
defaults and an optional body like a class header.

Two values of one data struct are `==` when every field is `==`, in field
order (Kotlin's data-class equality): String fields by content, Float fields
by IEEE 754 (a NaN field makes the values unequal), nested data structs field
by field, nullable fields by the nullable rule, enums by variant, classes by
identity or their `operator==`, and arrays by identity. A data struct that
declares `operator==` uses it instead. `!=` is the negation, and the same
equality is used for `D?` operands, `x in array` and `when` arms.

```seen
data struct Point(x: Int, y: Int)
let same = Point(1, 2) == Point(1, 2)     // true
```

### Regular struct (alias for class)

```seen
struct Config {
    var width: Int
    var height: Int
    var title: String
}
```

## Enums

### Simple enum

```seen
enum Direction {
    North
    South
    East
    West
}
```

### Using enums

```seen
let dir = Direction.North
```

The compiler has tested codegen for plain identifier variants. Treat payload
variants as experimental until a focused parser,
exhaustiveness, construction, and codegen test covers the exact form.

## Traits and impl

### Defining a trait

```seen
trait Printable {
    fun display(this: Printable) r: String
}
```

### Implementing a trait

```seen
impl Printable for Point {
    fun display(this: Point) r: String {
        return "({this.x}, {this.y})"
    }
}
```

### Trait constraints on generics

```seen
fun printItem<T: Printable>(item: T) {
    println(item.display())
}
```

Use `dyn Printable` where a tested call path needs runtime vtable dispatch.
Both trait and implementation signatures declare the receiver explicitly.

## Generics

### Generic functions

```seen
fun max<T>(a: T, b: T) r: T {
    if a > b { return a }
    return b
}
```

### Generic classes

```seen
class Stack<T> {
    var items: Array<T>

    static fun new() r: Stack<T> {
        return Stack { items: Array<T>() }
    }

    fun push(item: T) {
        this.items.push(item)
    }

    fun pop() r: T {
        return this.items.pop()
    }

    fun isEmpty() r: Bool {
        return this.items.length() == 0
    }
}
```

Closed source generic classes with `String` or `Array<Int>` arguments use concrete
field types and method signatures. String aggregates and native Array references
retain their distinct representations; an Array reference is not an inline copy
of its backing descriptor. Instantiations do not share a mutated template, and
runtime-owned containers retain their existing representation.
The [aggregate receiver example](../tests/fixtures/core-004d/CORE-004D_generic_receivers/aggregate_values.seen)
exercises field access, getters/setters, neighboring fields, aliases, nested
instantiations and cleanup across module boundaries.

This is not general free-function or method-own generic monomorphization.
Bare generic parameter or return slots that would require an aggregate ABI are
rejected rather than truncated, boxed or bitcast. A generic argument appearing
only inside a fixed-representation container does not by itself require a new
ABI; the function body must also remain valid under that representation.
Inferred direct calls undergo the same body checks as explicit type arguments.
Descriptor-only forwarding can remain erased; element access or construction
may require rejection. Move/borrow qualifiers also govern the implicit cleanup
checks rather than being discarded during representation analysis.
Use a concrete extractor when a result payload is an Array: for example,
`Result<Array<Job>, AsyncError>` returning `Array<Job>`, not an erased helper
returning bare `T`. Releasing the Result container does not release the returned
Array or its jobs; the assertion or application caller retains those owners.
Aggregate specializations with remaining open class arguments, unsupported trait
specializations and foreign/exported aggregate methods are rejected.

### Generic constraints

```seen
fun sort<T: Ord>(arr: Array<T>) r: Array<T> {
    // T must implement Ord
}
```

## Closures

```seen
let doubled = apply(nums, |x| x * 2)
let filtered = items.filter(|x| x > 0)
```

Closures use `|params| expression` syntax, or a block body whose last
expression is the value (Kotlin's `{ x -> stmt; value }`, which is also how
a [trailing lambda](#trailing-lambdas) is written):

```seen
let score = |x| {
    let base = x * x
    base + 1
}
```

A body that ends in a statement (an assignment, a loop) returns nothing
useful. A closure may read and change the locals around it: they are captured
where the closure is written and live as long as it does.

## Nullable Types

### Optional types with `T?`

```seen
var name: String? = null
name = "Alice"
```

### Safe access with `?.`

```seen
let len = name?.length()
let total = order?.price(quantity) ?: 0
let city = user?.address.city ?: "unknown"
```

`x?.member` reads a field and `x?.method(args)` calls a method, as in Kotlin:
when `x` is null the call does not run and the result is null; `x` itself is
evaluated once. After a `?.` the rest of the chain is skipped when the
receiver is null, so `user?.address.city` is null when `user` is, and
`a?.f().g()` calls neither method. `a?.b?.c` tests each nullable link, and
`!!` and `?:` apply to the whole chain (`user?.address!!.city`,
`user?.name() ?: "guest"`). A method that takes ownership of its receiver
(`own this`) cannot be called through `?.` (`E_OWNERSHIP_MOVE_FROM_PLACE`):
check the value with `!= null` first. An imported receiver function
(`import str.string.{lines}`, then `text?.lines()`) works through `?.` too.

A `?.` result is a real `T?`: null exactly when a receiver was null, so a
present member equal to its type's zero value stays present
(`counter?.count ?: -1` is `0` for a count of 0, and `counter?.count ==
null` is false). Kept in a binding, passed as an argument or returned it is
a `T?` like any other; as text it reads `null` when null. `?:`, `!!` and
`== null` test the chain directly, without making a `T?` first.

After `a?.b`, a plain `.c` is read only when `a` is present. When `b` is
itself nullable, `a?.b.c` is rejected (`E_NULLABLE_UNCHECKED`), as in
Kotlin: write `a?.b?.c`.

### Null coalescing with `??`

```seen
let displayName = name ?? "Anonymous"
```

`a ?: b` and `a ?? b` are the same operator. The fallback must be a value of
`a`'s payload type: `intMaybe() ?: 0` is an `Int`, but `intMaybe() ?: false`
is rejected (`E_ELVIS_TYPE`), as is a number of another width or an
unrelated class (a numeric literal takes the payload's type). `a ?: b ?: c`
tries each in turn. `?:` binds tighter than comparisons, so
`intMaybe() ?: 0 > 0` is `(intMaybe() ?: 0) > 0` (see
[Precedence](#precedence)).

### if-let pattern

```seen
if let n = name {
    println("Name is {n}")
}
```

`if let` currently compiles only for `Link<T>?` values. For other `T?` values,
use an `!= null` check (class types are smart-cast, see below) or `?:`.

### Null is checked at compile time

A class type `T` never holds `null`; only `T?` does. Assigning, returning,
passing or storing `null` where a `T` is expected is a compile error
(`E_NULL_NOT_ALLOWED`):

```seen
var current: Node = null      // error: declare it as Node?
var current: Node? = null     // ok
```

A `T?` must be checked before it is used as a `T`. Reading a field, calling
a method or indexing through a `T?`, or passing, returning or binding it
where a `T` is required, is a compile error (`E_NULLABLE_UNCHECKED`) unless
the value has been checked:

```seen
fun total(head: Node?) r: Int {
    var sum = 0
    var cursor = head
    while cursor != null {
        sum = sum + cursor.value     // smart cast: cursor is a Node here
        cursor = cursor.next
    }
    return sum
}

fun first(head: Node?) r: Int {
    if head == null {
        return -1
    }
    return head.value                // smart cast after the early return
}
```

`if x != null`, `if x == null { return }` (also `break`, `continue`,
`throw`) and `while x != null` smart-cast a `T?` local or parameter whose `T`
is a class. Inside the checked region `x.field`, `x.method()`, `f(x)` for a
`T` parameter, `let y: T = x` and `return x` use the checked value. The cast
ends where `x` is assigned, and a loop that assigns `x` is not narrowed by an
outer check. A `T?` field cannot be smart-cast (another reference may change
it): copy it to a local first, or use `?.` and `?:`:

```seen
let spare = holder.spare
if spare != null {
    use(spare)
}
let weight = holder.spare?.weight ?: 0
let node = maybeNode ?: fallbackNode
```

`x!!` is the value of a `T?` or `Option<T>`, as in Kotlin: it stops the
program when `x` is null, like `x.unwrap()`. On a value whose type can never
be null (`Int`, `String`, a class) the assertion is dead code, and where
Kotlin warns it is a compile error (`E_UNNECESSARY_NON_NULL_ASSERTION`):
remove the `!!` or declare the type as `T?`. Comparisons accept `T?`
operands directly (`name == "Alice"` is false when `name` is null), and a
checked local compares like its `T`:

```seen
fun greet(name: String?) r: String {
    if name == "Alice" { return "hi Alice" }   // false when name is null
    if name != null and name < "M" { return "early" }
    if name == null { return "hello" }
    return "hello " + name!!
}
```

A `T` is accepted wherever a `T?` is expected. The `Option` methods
(`isSome()`, `isNone()`, `unwrap()`, `unwrapOr(...)`, `expect(...)`) remain
available on a `T?`.

### Null dereference at run time

Code that is not checked at compile time can still hold a null handle. Every
field access, method call and array index checks the handle, and a null one
stops the program with the source location instead of reading invalid
memory:

```text
PANIC: null dereference: field access on a null object at account.seen:24
```

The check is a compare and a branch to a cold block; the optimizer removes it
where the handle is known to be non-null and hoists it out of loops where the
handle does not change.

## Result Types

### Result<T, E>

```seen
fun divide(a: Int, b: Int) r: Result<Int, String> {
    if b == 0 {
        return Err("division by zero")
    }
    return Ok(a / b)
}
```

### The `?` operator

Propagates errors to the caller:

```seen
fun compute() r: Result<Int, String> {
    let x = divide(10, 2)?
    let y = divide(x, 3)?
    return Ok(x + y)
}
```

The function (or closure) holding a `?` must return a `Result` whose error
type is the one being passed on; anything else is `error[E_TRY_OPERATOR]`.
In `main` and other functions without a `Result`, test the value with
`isOkay()`, or give a default with `unwrapOr`.

### Allocation errors

Allocation-heavy APIs expose fallible `try*` forms using the same
`Result<T, E>` style. `AllocError` carries the requested size plus current
runtime memory-budget state.

```seen
import core.result.{Result, Ok}
import core.unit.{Unit}
import memory.allocation.{AllocError, ensureAllocationBudget}

fun prepareBuffer(bytes: Int) r: Result<Unit, AllocError> {
    ensureAllocationBudget(bytes)?
    return Ok(Unit{})
}
```

Set `SEEN_MEMORY_LIMIT_BYTES` to enforce a process allocation budget from the
outside, or call `setMemoryLimitBytes(bytes)` inside a program.

### try / catch

Typed exception lowering is incomplete. The compiler reports
`E_THROW_UNSUPPORTED` for `throw` instead of silently omitting the statement.
Use `Result`, `Err`, and `?` for checked error propagation. Parsed `try` / `catch`
blocks do not provide exception propagation across function calls.

## String Interpolation

Use `{expression}` inside double-quoted strings:

```seen
let name = "World"
println("Hello, {name}!")

let x = 42
println("The answer is {x}")

let p = Point.new(3.0, 4.0)
println("Distance: {p.distanceTo(Point.new(0.0, 0.0))}")
```

A brace opens a value when a name, `(` or `-` follows it: `"{(a + b) * 2}"`.
Text such as `{ ` or `{1` stays text.

Use `{{` and `}}` for literal braces. This also applies to embedded JSON:

```seen
let document = "{{\"params\":{{}}}}"  // Decodes to {"params":{}}
```

When testing a parser, check the decoded input bytes rather than assuming
the source literal has the same brace count.

## Arrays and Collections

### Array literals

```seen
let nums = [1, 2, 3, 4, 5]
let names = ["Alice", "Bob", "Charlie"]
```

### Array<T> operations

```seen
var arr = Array<Int>()
arr.push(1)
arr.push(2)
let first = arr.get(0)
let len = arr.length()
```

### Array with initial size

```seen
let zeros = Array<Int>.withLength(100)
let buffer = Array<Int>(100)          // empty, capacity 100
let points = Array<Point>.withCapacity(100)   // the same, named
points.reserve(50)                    // room for 50 more
let filled = Array<Int>(100, 0)       // 100 zeros
```

A negative size, or one whose bytes do not fit the address space, stops the
program. An `Array` of a `data struct` stores the structs side by side in one
buffer, as in C++ or Rust; an `Array` of a class stores one handle per object.

### Sized array builder

`Array<T>(n) { i -> element }` builds an array of `n` elements, computing
element `i` from the block (Kotlin's `List(n) { ... }`). The array is
allocated once with capacity `n` and filled by a loop, so it never grows.
`n` is evaluated once. The block may contain statements; its last line is
the element:

```seen
let squares = Array<Int>(10) { i -> i * i }
let entities = Array<Entity>(n) { i -> Entity(i, 40 + i * 9) }
let table = Array<Array<Int>>(3) { r -> Array<Int>(4) { c -> r * 10 + c } }
let typed: Array<Int> = Array(3) { k -> k + 10 }   // T taken from the binding
let rows = Array<String>(count) { i ->
    let n = i + 1
    "row {n}"
}
```

The builder can be the initializer of `let`/`var`, the value of `return` or
of a single-expression function, the right side of an assignment, a field
default, or the element of another builder. Anywhere else (for example
directly as a call argument) it is `E_ARRAY_BUILDER_POSITION`: bind it to a
`let` first. The index needs a name (`{ i -> ... }`), the element type must
be written (`Array<T>`, or the binding's type), and the block must end with
an expression; wrap an `if` used as the element in parentheses:
`Array<Int>(n) { i -> (if i % 2 == 0 { i } else { 0 - i }) }`.

### HashMap

```seen
var map = HashMap<String, Int>()
map.insert("alice", 30)
map.insert("bob", 25)
let age = map.get("alice")
```

### Byte Buffers and Algorithms

```seen
let bytes = ByteBuffer.withCapacity(256)
bytes.reserve(1024)
bytes.push(255)

let raw = Int32Buffer.withCapacity(128)
raw.push(42)

let values = [5, 1, 3]
unstableSortInt(values)
let slot = lowerBoundInt(values, 3)

let scores = Array<Float>()
scores.push(3.5)
scores.push(1.25)
unstableSortFloat(scores)
```

See the [Collections API](api-reference/collections.md) for Vec, BTreeMap,
ByteBuffer, primitive buffers, sort/search helpers, priority queues, and more.

## Ranges

```seen
0..10      // exclusive: 0, 1, 2, ..., 9
-3..3      // exclusive: -3, -2, -1, 0, 1, 2
```

Inclusive `..=` syntax is not currently accepted by the parser.

## Operators

### Arithmetic

`+`, `-`, `*`, `/`, `%`

Integer arithmetic is defined for every input. `+`, `-`, `*`, unary `-` and
`abs()` wrap in two's complement on overflow, in every build profile:
`9223372036854775807 + 1` is `-9223372036854775808`. Division and remainder by
zero stop the program (`PANIC: integer division by zero at file.seen:LINE`),
and the one overflowing quotient, the minimum integer divided by `-1`, wraps to
the minimum integer with remainder `0`. A quotient is rounded toward zero and a
remainder has the sign of the dividend: `-3 / 2` is `-1` and `-3 % 8` is `-3`.

Shift counts are reduced to the operand width (`x << 70` on an `Int` shifts
by 6), so a shift never has an undefined result.

Compile with `--checked` (the checked build for development and tests) or
`--panic-on-overflow` to stop the program on overflow instead of wrapping: `+`, `-`, `*`, unary minus and `abs()` on every integer type
including the fixed-width ones (`Int8` ... `UInt64`), and shift counts outside
`0` up to the operand width minus one.

Code that wraps on purpose (hashes, checksums, random generators) uses
`wrappingAdd`, `wrappingSub`, `wrappingMul` and `wrappingNeg` from
`math.math`: they wrap in every build, including `--checked`, and compile to
the plain machine instruction. The standard library's hashes and generators
use them, so they give the same results in every build.

Floating-point arithmetic is strict IEEE 754 in every build profile, the same
as Rust: operations are evaluated in source order, NaN, infinities and signed
zero behave as the standard says, and `a * b + c` is rounded twice (it is not
fused into one multiply-add). Put `@fast_math` on a function to let the
optimizer reassociate, fuse and assume finite values inside that function
only:

```seen
@fast_math
fun dot(a: Array<Float>, b: Array<Float>) r: Float {
    var total = 0.0
    var i = 0
    while i < a.length() {
        total = total + a[i] * b[i]
        i = i + 1
    }
    return total
}
```

`--fast-math` applies the same relaxation to a whole program, and on x86-64
Linux lets vectorized loops call the C library's vector `sin`, `cos`, `exp`,
`log` and `pow`, whose last digits can differ from the scalar ones. Neither
changes memory safety; both change numeric results.

### Comparison

`==`, `!=`, `<`, `<=`, `>`, `>=`

`==` compares values: String contents, Float by IEEE 754 (`NaN != NaN`),
Bool, Char, enum variants, class instances by identity unless the class
declares `operator==`, and `data struct` values field by field (see
[Data struct](#data-struct-value-type)). Arrays compare by identity, as in
Kotlin. A `T?` operand follows Kotlin: `a == b` is true when
both are null, or both hold values that are equal as `T`; `!=` is its
negation. The ordering operators need values: a `T?` operand must be checked
first (`E_NULLABLE_UNCHECKED`), see [Nullable Types](#nullable-types).

### Membership

`x in array` is true when an element `==` x (any element type, nullable
needles included). `x in lo..hi` is `lo <= x and x < hi`. Any other right
operand is a compile error (`E012`): use `contains(...)` for a String or a
set and `containsKey(...)` for a map.
`x !in r` is `not (x in r)`.

### Type tests

`x is T` and `x !is T` (also `not is`) test a value's type. Seen keeps no
run-time class information, so `x is T` is true when a `T?` value holds a
value (T is its payload), when x's static type is T, or when an enum value is
the variant T. `x` is evaluated either way.

### Logical

`and`, `or`, `not` (also `&&`, `||`, `!`)

### Bitwise

`&`, `|`, `^`, `~`, `<<`, `>>`

Right shift follows the declared type of its left operand: unsigned integer
types use logical zero-filling shift, while signed integer types use arithmetic
sign-extending shift. The shift count is reduced modulo the left operand's bit
width, so every integer count has deterministic behavior.

### Compound assignment

`+=`, `-=`, `*=`, `/=`, `%=`, `&=`, `|=`, `^=`, `<<=`, `>>=`

### Precedence

From tightest to loosest. Apart from the bitwise operators, which Kotlin
spells as infix functions (`shl`, `and`), this is Kotlin's order:

| Level | Operators | Associativity |
|-------|-----------|---------------|
| postfix | `f(x)` `a.b` `a?.b` `a[i]` `x!!` `r?` | left |
| prefix | `-x` `+x` `!x` `not x` `~x` `&x` `*p` `await x` | right |
| cast | `x as T` | left |
| bitwise | `&` `\|` `^` | left |
| shift | `<<` `>>` | left |
| multiplicative | `*` `/` `%` | left |
| additive | `+` `-` | left |
| range | `..` | none |
| elvis | `?:` `??` | right |
| named checks | `in` `!in` `is` `!is` | left |
| comparison | `<` `>` `<=` `>=` | left |
| equality | `==` `!=` | left |
| conjunction | `and` `&&` | left |
| disjunction | `or` `\|\|` | left |
| assignment | `=` `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | right |

So `a ?: 0 > 0` is `(a ?: 0) > 0`, `a ?: b is T` is `(a ?: b) is T`,
`x in xs == found` is `(x in xs) == found`, `a < b in r` is `a < (b in r)`,
`n & 1 == 0` is `(n & 1) == 0` and `a + b << 2` is `a + (b << 2)`. Seen
keeps its bitwise operators tighter than arithmetic: parenthesize
`(a + b) << 2` when the sum is meant.

## Type Casting

Use `as` for type conversions:

```seen
let x: Int = 42
let f = x as Float
let s = x.toString()      // or "{x}"; `as` never makes text
```

Native 64-bit numeric casts give `Int64` the same conversion behavior as `Int`.
Casts from `Float32` or `Float`/`Float64` to signed-64 integers truncate toward
zero for finite, in-range inputs; they do not provide saturation. Conversions
back to floating types may round values beyond that type's exact precision.

On supported 64-bit targets, `Ptr`↔`Int`/`UInt64` casts preserve the pointer bits
using the physical pointer/word ABI. Converting an integer to a pointer does not
validate the address or extend an allocation's lifetime.

## Modules and Imports

### Import

```seen
import io
import collections.HashMap
```

### Visibility

`pub` makes declarations visible outside the module. Capitalized declaration
names are also public by convention, so both forms remain valid:

```seen
pub fun publicFunction() {
    // accessible from other modules
}

class PublicByName {
    // capitalized declarations are externally visible
}

fun privateFunction() {
    // only accessible within this module
}
```

Package-private declarations are visible inside the same package and rejected
from outside-package imports.

Visibility applies to declarations, not to class members: every field and
method of a class is reachable wherever the class is. A class whose fields
carry an invariant that memory safety depends on is declared `@unsafe class`,
which makes touching those fields outside its own methods an unsafe operation
([unsafe enforcement](migration/unsafe-enforcement.md#classes-whose-fields-carry-a-safety-invariant)).

### Package imports

```seen
import package_name
import package_name::src::module.{Symbol}
import local_module.{Thing}
```

Prebuilt package artifacts expose declarations through `interface.index.tsv`
and link implementation objects through `objects.tsv`.

### Which modules are compiled

A build compiles the entry file and every module it imports, directly or
through other imports, plus the modules a project's `Seen.toml` lists under
`modules`. Nothing else is compiled. In particular, a file is never pulled in
because of its name: `parser_helpers.seen` next to `parser.seen` is compiled
only if something imports it or the manifest lists it.

```seen
// main.seen
import main_helper.{helperValue}   // main_helper.seen is compiled because of this import
```

## Effects and Capabilities

Functions can declare required capabilities with `effect(Token)`:

```seen
effect(FileToken)
fun readConfig(token: FileToken) r: String {
    return readText("config.toml")
}

@using(FileToken)
fun start(token: FileToken) r: String {
    return readConfig(token)
}
```

Effects propagate through calls; missing or wrong capability tokens are
diagnosed by the compiler.

## Annotations

Annotations start with `@` and attach metadata to declarations:

```seen
@using(FileToken)
fun readConfig(token: FileToken) r: String {
    return readText("config.toml")
}

@repr(C)
class NativePoint {
    var x: Float
    var y: Float
}
```

`@using(...)` declares capability tokens; it is not a native-library linker
directive. Declare linker dependencies in `[native.dependencies]` in
`Seen.toml`. Common annotations include `@using`, `@export`, `@cfg`,
`@compute`, `@derive`, and `@reflect`.

## Operator Overloading

```seen
class Vec2 {
    var x: Float
    var y: Float

    fun operator+(other: Vec2) r: Vec2 {
        return Vec2.new(this.x + other.x, this.y + other.y)
    }

    fun operator*(scalar: Float) r: Vec2 {
        return Vec2.new(this.x * scalar, this.y * scalar)
    }
}
```

The operator symbol is part of the method name; `operator fun +` is not the
active grammar. A class, struct or data struct can declare:

| Method | Used by |
| --- | --- |
| `operator+`, `operator-`, `operator*`, `operator/`, `operator%` (one parameter) | `a + b` ... `a % b`, and the compound assignments |
| `operator==`, `operator!=` | `a == b`, `a != b` |
| `operator<`, `operator<=`, `operator>`, `operator>=` | ordering |
| `operator-()` (no parameter) | `-a` |
| `operator!()` | `!a` / `not a` |
| `operator[](index: Int)` | `a[i]` (reading) |

`a + b` is the call `a.operator+(b)` with the left operand as receiver, so
the result has the method's return type (`v * 2.0` above is a `Vec2`) and is
owned like any call result. A class that declares only `operator==` gets
`!=` as its negation. `x == null` never calls `operator==`, and a `T?`
operand is compared by the nullable rule, calling `operator==` only when
both sides hold a value.

## Ownership and References

Every class instance, array and container has one owner. Assigning it,
returning it, storing it or passing it to an `own` parameter moves it; the old
name cannot be used afterwards. The compiler frees an owner when its scope
ends, so ordinary code calls no `.free()`. `String` is a value type: reusing a
string copies it cheaply.

Parameters are borrowed by default. The compiler infers whether a function
only reads a parameter (`borrow`), changes it (`ref`) or keeps it (`own`),
and the same for `this`. You can write the word to fix an API; it is checked.

```seen
class Cart {
    var items: Array<Item>
    var total: Int

    fun add(item: Item) {            // inferred: ref this, own item
        this.total = this.total + item.price
        this.items.push(item)
    }
}
```

The reference check rejects a reference that could outlive its value and a
change to a value while something else reads it, such as pushing to an array
while a `let` binding still points at one of its elements. For graphs and
back-pointers use `Link<T>`; for groups of short-lived values use
`region { }`. There are no lifetime annotations and no safety modes. See
[Memory Model](memory-model.md).

## Unsafe Blocks

Raw pointer and foreign operations are compile errors (`E_UNSAFE_REQUIRED`)
outside an unsafe context: dereference (`*p`), address-of (`&x`), indexing and
arithmetic on `*T` bindings, the `ptr_*` intrinsics, `transmute`, raw memory
intrinsics, calls to `extern` functions and calls to an `unsafe fun`.

`&x` is the address of the local `x`'s slot for every type. For a class local
the slot holds the handle, so `*(&c)` is `c`; the object's own address is the
cast `c as *T`. A `@repr(C)` data local is stored in its slot, so `&info`
passes the struct itself to C.

```seen
extern "C" fun getpid() r: Int32

fun currentProcess() r: Int {
    var pid = 0
    unsafe {
        pid = getpid() as Int
    }
    return pid
}

// The whole body is an unsafe context; every call needs one too.
unsafe fun readSlot(address: Int) r: Int {
    return ptr_deref_i32(address) as Int
}
```

Methods use the decorator spelling `@unsafe`. The rule has no opt-out and
applies to all code. See
[Migrating to enforced `unsafe`](migration/unsafe-enforcement.md) for the
exact rule.

## Defer

Execute cleanup code when leaving a scope:

```seen
fun processFile(path: String) {
    let file = File.open(path)
    defer { file.close() }

    // file is automatically closed when scope exits
    let content = file.readContent()
}
```

A `defer` body (a block, or one statement: `defer file.close()`) runs on
every exit from its scope: the end of the block, `return`, `break`,
`continue` and `?` propagation. Several defers run newest first. A returned
value is computed before the defers run, so `defer { x = 0 }` does not
change what `return x` returns. Panics abort the process without running
defers. A `defer` body cannot `return` from the function
(`error[E_DEFER_RETURN]`): the function is already returning.

### errdefer

Only executes if the scope exits with an error: a returned `Err` or a `?`
that propagates one. On such an exit defers and errdefers run together,
newest first.

```seen
fun allocateResource() r: Result<Resource, String> {
    let res = acquire()
    errdefer { release(res) }

    let configured = configure(res)?  // if this fails, res is released
    return Ok(configured)
}
```

## Type Aliases

```seen
type Callback = (Int) -> Int
type StringList = Array<String>
```

### Distinct types

```seen
distinct Meters = Float
distinct Seconds = Float

// Meters and Seconds are incompatible even though both are Float
```

A distinct type is a new type with its target's representation. A Meters
value is not a Float, a Float value is not a Meters, and a Seconds is not a
Meters, wherever a value meets a declared type: arguments, returns,
`let`/`var` initializers, assignments (compound ones too), struct fields,
array elements and type arguments (`Array<Seconds>` is not `Array<Meters>`)
are `E_DISTINCT_TYPE`; arithmetic mixing two of them (or one and a plain
Float value) is `E_DISTINCT_TYPE`, and comparing them (`==`, `!=`, `<`,
...) is `E012`. Conversions are explicit, with `as`:

```seen
fun pace(d: Meters, t: Seconds) r: Float { return (d as Float) / (t as Float) }

let d: Meters = 100.0          // a literal is a value of any distinct type of its kind
let t = 9.58 as Seconds
let longer = d * 2.0 + d       // arithmetic of one distinct type stays Meters
let fromSeconds = (t as Float) as Meters
```

A distinct type of a class works the same way (`distinct Ledger = Holder`:
`h as Ledger`, `l as Holder`); it does not take the class's extensions or
trait implementations.

## Extension Methods

```seen
fun String.isBlank() r: Bool {
    return this.trim() == ""
}
```

## Next Steps

- [CLI Reference](cli-reference.md) -- compiler commands and flags
- [Memory Model](memory-model.md) -- ownership, regions, borrowing
- [API Reference](api-reference/index.md) -- standard library
