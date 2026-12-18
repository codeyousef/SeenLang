# seen/lua

Lua 5.4 for Seen, bound directly to the Lua C API of the system `liblua5.4`
(no C shim). `LuaState` owns one interpreter state:

```seen
import seen_lua.lua.{LuaState, LUA_OK}

let lua = LuaState.create()
lua.openLibs()
if lua.doString("return 6 * 7") == LUA_OK { println(lua.getInt(-1).toString()) }
lua.close()
```

Requires `liblua5.4` (Arch: `lua54`, Debian/Ubuntu: `liblua5.4-dev`). The
package requests the `ffi`, `unsafe` and `native-link` capabilities.
