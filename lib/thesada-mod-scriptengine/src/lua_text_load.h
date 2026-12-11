// thesada-fw - lua_text_load.h
// Every chunk ScriptEngine loads is source text, never precompiled bytecode.
// Host-tested against the Lua fork in test/test_lua_stdlibs.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <string.h>

extern "C" {
#include <lua/lua.h>
#include <lua/lauxlib.h>
}

// lua_load in text mode. in: state, reader, its data, chunk name.
// out: LUA_OK with the chunk pushed, else the error pushed.
inline int luaLoadTextReader(lua_State* L, lua_Reader reader, void* ud, const char* name) {
  return lua_load(L, reader, ud, name, "t");
}

// luaL_loadstring in text mode: same length and chunk name, so the same
// messages. in: state, NUL-terminated code. out: as luaLoadTextReader.
inline int luaLoadTextString(lua_State* L, const char* code) {
  return luaL_loadbufferx(L, code, strlen(code), code, "t");
}
