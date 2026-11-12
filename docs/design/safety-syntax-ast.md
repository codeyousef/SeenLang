# Safety syntax: what the parser produces (FEL-3127, work item P)

This is the contract between the parser and the ownership, borrow, drop and
region checkers. It covers design sections 3.3, 3.6, 3.7 and 3.9 of
`memory-safety-model.md`. All node types live in
`compiler_seen/src/parser/real_parser.seen`.

Two rules hold for everything below:

- **Nothing existing changes shape.** Every new field defaults to the empty
  string, and every new fact that is not a field is an internal decorator that
  existing passes do not look up. A program that does not use the new syntax
  produces the same AST as before.
- **The parser records what was written, not what it means.** Whether a `let`
  binds an owner or a borrow is decided from the initialiser by the shared rule
  of design section 3.9 (work item S). The parser only records the keyword.

## Summary

| Source | Node | Read |
|---|---|---|
| `let x = e` | `StatementNode` | `kind == "Let"`, `bindingKind == ""` |
| `var x = e` | `StatementNode` | `kind == "Var"`, `bindingKind == ""` |
| `ref x = place` | `StatementNode` | `kind == "Let"`, `bindingKind == "ref"` |
| `for x in c` | `StatementNode` | `kind == "ForIn"`, `bindingKind == ""` |
| `for ref x in c` | `StatementNode` | `kind == "ForIn"`, `bindingKind == "ref"` |
| `fun m(ref this)` | `FunctionNode` | `functionReceiverConvention(fn) == "ref"`; no `this` entry in `fn.params` |
| `fun f(ref a: T)` | `ParamNode` | `parameterConvention(p) == "ref"` (type name keeps its `ref:` prefix, as today) |
| `(ref T, U) -> R` | `TypeNode` | `typeName == "(ref:T,U) -> R"` |
| `r: borrow T` | `FunctionNode` | `functionReturnConvention(fn) == "borrow"`; `fn.returnType` is plain `T` |
| `outside { }` in a region | `StatementNode` | `kind == "Outside"`, body in `thenBranch` |
| `promote(v)` | `ParserExpressionNode` | `kind == "Call"`, `callee == "promote"`, one argument |
| `Link<T>`, `Link<T>?` | `TypeNode` | `typeName == "Link<T>"`, `isNullable` |
| `@linkable class C` | `ClassNode` | `cls.hasDecorator("linkable")` |

## 1. Bindings: `let`, `var`, `ref`

`StatementNode` has one new field:

```
var bindingKind: String     // "" (default) or "ref"
```

- `ref x = place` and `ref x: T = place` give `kind == "Let"` with
  `bindingKind == "ref"`. `variableName`, `variableType` and `initializer` are
  filled exactly as for `let`.
- `let` and `var` are unchanged: `kind` is `"Let"` or `"Var"` and
  `bindingKind` is `""`. `let mut x` is still `kind == "Var"`.
- Helper: `statementIsRefBinding(stmt)`.

Why `kind` stays `"Let"`: every existing pass (codegen, type checker, dead-code
scan, string collection) already handles `"Let"`, so a `ref` binding is
declared and lowered as an immutable alias of the initialiser's handle until
the checkers and drop elaboration treat it specially. Consumers that need the
exclusive borrow must test `bindingKind`, not `kind`.

Recognition is contextual. A statement starts a `ref` binding only when the
token `ref` is followed, on the same line, by a name and then `=` or `:`.
`ref = 1`, `ref.field`, `ref(x)` and a variable named `ref` keep their old
meaning.

Parse errors (`E_SYNTAX_REF_BINDING`):

- `ref x` or `ref x: T` with no initialiser: a borrow needs a place.
- `ref x = <literal>` (number, string, character, boolean, `null`): a literal
  is a temporary, not a place. Every other initialiser shape is left to the
  reference check, because `ref x = f()` is legal when `f` returns `ref T`.

## 2. Loops: `for ref x in c`

`kind == "ForIn"`, `bindingKind == "ref"`, loop variable in `variableName`,
iterable in `expression`, body in `loopBody` (all as for a plain `for`).
Helper: `statementIsRefLoop(stmt)`.

`for ref in xs` (a loop variable that is itself named `ref`) is not a `ref`
loop: the form needs a name between `ref` and `in`.

Parse error (`E_SYNTAX_FOR_REF`): `for ref x` not followed by `in`.

## 3. Parameter and receiver conventions

Parameter conventions are unchanged in representation: the convention is a
prefix on `param.paramType.typeName` (`borrow:T`, `ref:T`, `own:T`, `move:T`).
Use `parameterConvention(param)` to read it; it returns `""`, `"borrow"`,
`"ref"`, `"own"` or `"move"`.

New: a receiver convention without a type.

```
fun bump(ref this) r: Int
fun peek(borrow this) r: Int
fun finish(own this) r: Void
```

- The receiver is **not** added to `fn.params`. The method has the implicit
  receiver it has always had, so existing passes see an ordinary method.
- The convention is recorded as an internal decorator on the function:
  `AnnotationNode` with `name == "receiver_convention"` and `arguments[0]` in
  `borrow`, `ref`, `own`, `move`.
- Read it with `functionReceiverConvention(fn)`. It returns `""` when the
  method declares none (the default convention of design O4 then applies). It
  also answers for the older typed form `fun m(ref this: Foo)`, where the
  receiver stays in `fn.params[0]` with a prefixed type exactly as before.
- `self` is accepted as a synonym of `this`, as elsewhere.

Parse errors:

- `E_SYNTAX_RECEIVER`: an untyped receiver convention that is not the first
  parameter, or a second receiver.
- `E_SYNTAX_CONVENTION`: two conventions on one parameter (`ref own x: T`).

Two fixes to convention parsing that the new syntax needs:

- A convention word is only a convention when a parameter name follows it.
  `fun f(borrow: Int)` now declares a parameter named `borrow`; before, the
  parameter was silently dropped.
- Conventions are matched by token kind as well as by English spelling, so the
  translated keywords (`مرجع`, `参照`, `ссылка`, ...) work in parameter lists.
  Before, only the English words were recognised there.

### Conventions in function types (FEL-3119)

A parameter of a function type may carry a convention:

```
fun drive(ref stats: Stats, step: (ref Stats, Int) -> Int) r: Int
```

- The type is spelled with the same prefix declared parameters use:
  `(ref:Stats,Int) -> Int`. A parameter written without a convention
  borrows. `move` is accepted and means `own`.
- The word is a convention only when a type follows it (a name or `(`), and
  it is matched by token kind, so the translated keywords work.
- A call through a function value passes each argument as its type says.
  A named function may be used as a value of a function type it fits: a
  `ref` parameter needs `ref` in the type, an `own` parameter needs `own`,
  and a borrowing function may stand where the type says `ref`. Where no
  function type is expected, every parameter must borrow.
- Read conventions with `functionTypeParameterConvention(spelling, index)`
  in `typechecker/ownership_rules.seen`. Code generation is unchanged: every
  function type lowers to `ptr`.

## 4. Borrowed return types

```
fun first(borrow this) r: borrow T
fun slot(ref this, i: Int) r: ref T?
```

- `fn.returnType` holds the plain type (`T`, with `isNullable` as written).
  The type name carries **no** prefix, so type mapping and codegen are
  unaffected.
- The convention is an internal decorator on the function:
  `name == "return_convention"`, `arguments[0]` is `borrow` or `ref`.
- Read it with `functionReturnConvention(fn)`; `""` means an owned or `Copy`
  result.
- The arrow and colon return forms (`-> borrow T`, `: borrow T`) are accepted
  the same way.

Recognition is contextual: `borrow`/`ref` after the return marker is a
convention only when a type starts on the same line after it, so a type that
is itself named `ref` or `borrow` still parses.

Parse error (`E_SYNTAX_RETURN_CONVENTION`): `own` or `move` in that position.
A function already hands its result to the caller; only `borrow` and `ref`
mean something on a return type.

## 5. Regions: `outside` and `promote`

`region { }` is unchanged: `kind == "Region"`, strategy in
`variableType.typeName`, optional name in `variableName`, body in
`thenBranch`.

`outside { body }`:

- `StatementNode` with `kind == "Outside"` and the body in `thenBranch`.
- It is recognised only lexically inside a `region` block and only as
  `outside` followed by `{` on the same line. Anywhere else `outside` is an
  ordinary identifier, as before.
- Inside the `outside` body the parser is back at region depth zero: a nested
  `region { }` starts a new region and may contain its own `outside`.
- **Not lowered yet.** No existing pass knows `"Outside"`, so until work item
  G lands the body is neither checked nor emitted. G must add the kind to the
  statement walkers that list `"Region"`/`"Unsafe"` (semantic check, dead-code
  scan, string collection, statement lowering).

`promote(v)`:

- No new node. It is a normal call: `kind == "Call"`, `callee == "promote"`,
  `arguments[0]` is the value. Today it reports `E009 unresolved function`
  unless the program defines its own `promote`; G turns it into the builtin.
- `promote` is not reserved. A user function of that name still wins until G
  decides otherwise.

## 6. Links

Nothing new in the parser.

- `Link<T>`, `Link<Node<T>>?`, `Array<Link<City>>` parse as generic type
  names: `typeName` holds the full text (`Link<Node<T>>`), `isNullable` the
  trailing `?`.
- `@linkable` is an ordinary decorator: `cls.hasDecorator("linkable")`.
- `link(x)` is an ordinary call with `callee == "link"`.

## 7. `inout`

Not implemented and not part of the design, which uses `ref`. The keyword
tables still carry an inert `inout` entry; it maps to no token.

## 8. Keywords and other languages

No token type was added. `ref`, `borrow`, `own` and `move` already had tokens
and translations in `languages/*/*-keywords-memory.toml`. `outside` and
`promote` are contextual identifiers; their translations are aliases in
`languages/*/*-builtins.toml`, the same mechanism that translates `this` and
the return label `r`. `link` and `Link` are left to work item L.

| English | ar | es | ja | ru | zh |
|---|---|---|---|---|---|
| `ref` | `مرجع` | `referencia` | `参照` | `ссылка` | `引用` |
| `borrow` | `استعر` | `prestar` | `借用` | `заимствовать` | `借用` |
| `own` | `ملك` | `propio` | `所有` | `владение` | `拥有` |
| `outside` | `خارج` | `fuera` | `外側` | `снаружи` | `外面` |
| `promote` | `ترقية` | `promover` | `昇格` | `повысить` | `提升` |

## 9. Non-Latin scripts: struct literals and null

Both matter to the 3.9 table, because "literal or constructor" must be
recognised the same way in every keyword language.

- `Name{ field: value }` is a `StructLiteral` (`literalType` is the type
  name) in every script. Names starting with an ASCII capital are recognised
  as before; names starting with any non-ASCII character (Arabic, CJK,
  Cyrillic) are recognised by the `{ NAME :` lookahead, and the empty form
  `Name{}` only for a class declared earlier in the same file. Before this
  fix such literals were parsed as UI trailing blocks.
- Every spelling of null (`null`, `عدم`, `空`, `ноль`, `nulo`) reaches the
  parser with the token value `null` (the lexer normalises it), so null is
  always `kind == "VarExpr"` with `variableName == "null"`, as it has been
  for English.

## 9a. Generic extension functions (F10, safety-ergonomics 10.3)

- `fun Box<T>.get() r: T`: every top-level receiver type argument that is a
  bare name (optionally with bounds, `Box<T: Ord + Eq>`) is recorded as an
  internal `receiver_type_argument` decorator (arguments: name, modifier).
- At the end of each parse, a receiver argument that names no type visible in
  the file becomes a `generic_parameter` decorator, exactly the decorator
  `fun <T> Box<T>.get()` produces. Visible means: a builtin type (the list in
  `parserIsBuiltinTypeName`, mirroring `semanticIsBuiltinType` and
  `semanticBuiltinGenericArity`), a class, enum or data type declared in the
  file, or a name or alias in an explicit `import a.b.{Name}` list.
- Implicit receiver parameters come first, then the function's own
  (`fun Box<T>.map<U>` gives `T`, `U`), so call-site type arguments bind in
  the same order as with `fun <T> Box<T>.map<U>`.
- Read the generic names as before: `generic_parameter` decorators,
  `genericParameterNameAt`. Nothing needs to look at
  `receiver_type_argument`.
- An implicit parameter mentioned nowhere else in the signature or body gets
  the warning `W_EXTENSION_TYPE_PARAMETER` ("`Usr` is not a type here, so it
  is a type parameter; did you mean `User`?", suggestion within edit distance
  2). It is carried as an internal `parser_warning` decorator on the function
  (code, message, line, column) and reported by the frontend.
- `fun <T> Box<T>.get()` (F10b) was already accepted by the current parser;
  only the frozen seed lacks it.

Deviation from the design: 10.3 places the "is this a type in scope?"
decision in the checker (`resolveSemanticTypeRef`). It is made in the parser
instead because codegen instantiates generics from the same decorators and
cannot see checker results (memory-safety-model section 1). The cost is that a
type reachable only through a wildcard import or an unlisted prelude type
would be read as a type parameter; Seen imports name their symbols, and the
typo warning catches an unused misreading.

## 9b. Statement-level `if let`

`if let x = e { } [else { }]` as a statement is `kind == "IfLet"`, the same
node an `else if let` chain already produced (binding in `variableName`,
value in `condition` or `expression` exactly as `parseIfStatement` fills
them). Before, the statement form became an `If` on a variable named `let`
and the following statement was lost. Same fix as safety/borrow 054818d7.

## 10. Initialiser shapes for the section 3.9 table

The parser does not classify initialisers; work item S does. The expression
kinds that correspond to the rows of the table are:

| Table row | `initializer.kind` |
|---|---|
| literal, constructor, call | `Literal`, `StructLiteral`, `ArrayLiteral`, `Call`, `MethodCall` |
| name | `VarExpr` |
| field, element, safe navigation | `MemberAccess`, `IndexAccess`, `SafeNavigation` |
| `if`/`when` expression | `IfExpression`, `WhenExpression` |

## 11. Diagnostics

Syntax errors for the new constructs are reported through the normal frontend
diagnostics with these codes: `E_SYNTAX_REF_BINDING`, `E_SYNTAX_FOR_REF`,
`E_SYNTAX_RECEIVER`, `E_SYNTAX_CONVENTION`, `E_SYNTAX_RETURN_CONVENTION`.
The parser stores each one in the tree as a marker item (`ItemNode` with
`itemType == "SyntaxError"`, code in `name`, message in `importPath[0]`, plus
`line`/`column`); `frontendAddUnsupportedPayloadEnumDiagnostics` in
`bootstrap/frontend.seen` turns them into errors right after parsing, before
any other pass runs. Passes that walk `program.items` never see them on a
successful parse.

## 12. Seeing the AST

`SEEN_TRACE_PARSER=1 seen check file.seen` prints one line per function and
method. The safety facts are appended to it: `receiver=ref`, `returns=borrow`
and `safety=[ ref:x for_ref:y region outside promote ]` (constructs in source
order), and `generics=[ T U ]` when the function has generic parameters.
`tests/misc_root_tests/seen_safety_syntax_contract.sh` asserts on these
lines.

## 13. Known side effects and gaps

- A function that carries `receiver_convention` or `return_convention` has a
  decorator, and the dead-code pass skips unused-parameter warnings (W003) for
  any decorated function.
- Code generation does not strip the `ref:` and `own:` parameter prefixes
  (only `move:` and `borrow:`), so a free function with a `ref` or `own`
  parameter of class type passes `seen check` but fails in the optimizer. This
  predates the parser work and belongs to the shared-kernel and drop items.
- Columns count characters (UTF-8 code points) in every script. Before
  FEL-3127 the lexer subtracted a token's byte length from a column it
  advanced per character, so non-ASCII lines reported early or negative
  columns (a Japanese `参照 x = 5` at column 5 reported column 1).
