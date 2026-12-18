# Scripting

Lua is not part of `seen_std`. The `seen/lua` package (`packages/seen_lua`,
module `seen_lua.lua`) binds the Lua 5.4 C API of `liblua5.4` directly.

| Type | Purpose |
|------|---------|
| `LuaState` | Owns one `lua_State`: run code (`doString`, `doFile`, `pcall`), move values across the stack, read and write globals and tables |
