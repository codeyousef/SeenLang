# Binary Serialization

## @derive(Serialize, Deserialize)

Auto-generate binary serialization for classes:

```seen
@derive(Serialize, Deserialize)
class GameState {
    var level: Int
    var score: Int
    var playerName: String
}
```

This generates `serialize()` and `deserialize()` methods that encode/decode the class fields to/from binary format.

## Binary Buffer

Low-level binary buffer API:

```seen
import core.binary
```

| Function or method | Signature | Description |
|----------|-----------|-------------|
| `newBinaryBuffer` | `(capacity: Int) r: BinaryBuffer` | Empty buffer with room for `capacity` bytes |
| `binaryBufferLength` | `(buffer: BinaryBuffer) r: Int` | Bytes written so far |
| `length` | `() r: Int` | The same, as a method |
| `writeInt` | `(value: Int) r: Void` | Append 8 bytes |
| `writeFloat` | `(value: Float) r: Void` | Append 8 bytes |
| `readInt` | `(offset: Int) r: Int?` | Value at a byte offset, or `null` past the end |
| `readFloat` | `(offset: Int) r: Float?` | Value at a byte offset, or `null` past the end |

### Example

```seen
let buffer = newBinaryBuffer(1024)
buffer.writeInt(42)
buffer.writeFloat(3.14)
println("{buffer.length()} bytes, first {buffer.readInt(0) ?: 0}")   // 16 bytes, first 42
```

## RLE Compression

Run-length encoding for binary data:

```seen
import core.compress
```

| Function | Signature | Description |
|----------|-----------|-------------|
| `compressRLE` | `(source: Array<UInt8>) r: Array<UInt8>` | Compress data |
| `decompressRLE` | `(packed: Array<UInt8>) r: Array<UInt8>?` | Original data, or `null` when `packed` is not valid |

## Packets

Network packet utilities:

```seen
import core.packet
```

| Function | Signature | Description |
|----------|-----------|-------------|
| `packetHeaderId` | `(header: Int) r: Int` | Extract packet ID from header |
| `packetHeaderLength` | `(header: Int) r: Int` | Extract payload length from header |

### @packet Decorator

For network protocol types:

```seen
@packet(id = 1)
class LoginRequest {
    var username: String
    var password: String
}
```

## @binary Decorator

Mark a class for binary layout:

```seen
@binary
class RawData {
    var header: Int
    var payload_size: Int
    var checksum: Int
}
```
