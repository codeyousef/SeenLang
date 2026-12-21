# Reflection

## @reflect

Enable runtime type information (RTTI) for a class:

```seen
@reflect
class Entity {
    var id: Int
    var name: String
    var health: Float
}
```

The `@reflect` decorator generates metadata that can be queried at runtime.

## Generated methods

| Method | Return | Description |
|--------|--------|-------------|
| `getTypeName()` | `String` | Name of the class |
| `getFieldCount()` | `Int` | Number of fields |
| `getFieldNames()` | `Array<String>` | Field names in declaration order |
| `getFieldValue(index: Int)` | `Int` | Value of a whole-number field |
| `setFieldValue(index: Int, value: Int)` | `Void` | Store a whole-number field |

## Helpers

```seen
import core.reflect
```

| Function | Signature | Description |
|----------|-----------|-------------|
| `reflectHasField` | `(fieldNames: Array<String>, name: String) r: Bool` | Check if field exists |
| `reflectFieldIndex` | `(fieldNames: Array<String>, name: String) r: Int` | Get field index (-1 if not found) |

## Usage

```seen
@reflect
class Player {
    var name: String
    var score: Int
    var level: Int
}

fun main() {
    let player = Player { name: "Alice", score: 100, level: 5 }

    // Get field names
    let fields = player.getFieldNames()
    for field in fields {
        println("Field: {field}")
    }
    // Output:
    //   Field: name
    //   Field: score
    //   Field: level

    // Check field existence
    if reflectHasField(fields, "score") {
        let idx = reflectFieldIndex(fields, "score")
        println("score is at index {idx}")
    }
}
```

## Combining with @derive

Reflection works well with derive macros:

```seen
@reflect
@derive(Debug, Clone, Json)
class Config {
    var name: String
    var port: Int
    var debug: Bool
}

fun main() {
    let config = Config { name: "app", port: 8080, debug: true }

    // Reflection
    let fields = config.getFieldNames()
    println("Fields: {fields.length()}")

    // Debug (from @derive(Debug))
    println(config.debug())

    // JSON (from @derive(Json))
    println(config.toJson())
}
```

## Limitations

- Reflection only provides field names, not field types at runtime
- Only works on classes decorated with `@reflect`
- Field access is by index, not by name (use `reflectFieldIndex` to map)
