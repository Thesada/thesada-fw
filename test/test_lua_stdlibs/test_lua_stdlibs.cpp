// Host tests for lua_stdlibs.h and lua_text_load.h, built against the Lua
// fork the boards link.
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include <string>
#include "lua_stdlibs.h"
#include "lua_text_load.h"

static lua_State* L = nullptr;
static char out[128];

void setUp(void) {
  L = luaL_newstate();
  luaOpenLibs(L);
}

void tearDown(void) {
  lua_close(L);
  L = nullptr;
}

// in: Lua chunk returning one value. out: tostring of it, or "error: <msg>".
static const char* run(const char* code) {
  if (luaL_dostring(L, code) != LUA_OK) {
    snprintf(out, sizeof(out), "error: %s", lua_tostring(L, -1));
  } else {
    const char* s = luaL_tolstring(L, -1, nullptr);
    snprintf(out, sizeof(out), "%s", s ? s : "(nil)");
    lua_pop(L, 1);
  }
  lua_settop(L, 0);
  return out;
}

// The premise: the fork's own luaL_openlibs leaves the names, not the tables.
void test_fork_openlibs_alone_leaves_name_strings(void) {
  lua_State* raw = luaL_newstate();
  luaL_openlibs(raw);
  lua_getglobal(raw, "math");
  TEST_ASSERT_EQUAL_INT(LUA_TSTRING, lua_type(raw, -1));
  lua_close(raw);
}

void test_globals_are_library_tables(void) {
  TEST_ASSERT_EQUAL_STRING("table table table",
      run("return type(math) .. ' ' .. type(table) .. ' ' .. type(string)"));
}

void test_function_syntax_calls_work(void) {
  TEST_ASSERT_EQUAL_STRING("a,b", run("return table.concat({'a', 'b'}, ',')"));
  TEST_ASSERT_EQUAL_STRING("2", run("return math.floor(2.7)"));
  TEST_ASSERT_EQUAL_STRING("x=7", run("return string.format('x=%d', 7)"));
  TEST_ASSERT_EQUAL_STRING("3", run("local t = {} table.insert(t, 3) return t[1]"));
}

void test_method_syntax_still_works(void) {
  TEST_ASSERT_EQUAL_STRING("ABC 05", run("return ('abc'):upper() .. ' ' .. ('%02d'):format(5)"));
}

// The require cache and the global hold the same table.
void test_loaded_table_matches_global(void) {
  luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
  const char* const names[] = {"math", "table", "string"};
  for (const char* name : names) {
    lua_getfield(L, -1, name);
    lua_getglobal(L, name);
    TEST_ASSERT_TRUE_MESSAGE(lua_istable(L, -1), name);
    TEST_ASSERT_TRUE_MESSAGE(lua_rawequal(L, -1, -2), name);
    lua_pop(L, 2);
  }
  lua_pop(L, 1);
}

// A stock opener returns the table and sets no global.
static int stockOpen(lua_State* S) {
  lua_newtable(S);
  lua_pushinteger(S, 42);
  lua_setfield(S, -2, "answer");
  return 1;
}

void test_stock_opener_table_is_stored(void) {
  luaOpenStdLib(L, "stock", stockOpen);
  TEST_ASSERT_EQUAL_INT(0, lua_gettop(L));
  TEST_ASSERT_EQUAL_STRING("42", run("return stock.answer"));
}

// --- lua_text_load.h ---

static int appendDump(lua_State*, const void* p, size_t n, void* ud) {
  static_cast<std::string*>(ud)->append(static_cast<const char*>(p), n);
  return 0;
}

// in: Lua source. out: its precompiled bytecode.
static std::string bytecodeOf(const char* code) {
  std::string bin;
  TEST_ASSERT_EQUAL_INT(LUA_OK, luaL_loadstring(L, code));
  TEST_ASSERT_EQUAL_INT(0, lua_dump(L, appendDump, &bin, 0));
  lua_settop(L, 0);
  return bin;
}

// Hands out a buffer 16 bytes at a time, as executeFile hands out a file.
struct Chunks { const std::string* s; size_t off; };
static const char* readChunks(lua_State*, void* ud, size_t* size) {
  Chunks* c = static_cast<Chunks*>(ud);
  size_t left = c->s->size() - c->off;
  *size = left < 16 ? left : 16;
  const char* p = c->s->data() + c->off;
  c->off += *size;
  return *size ? p : nullptr;
}

// in: loader result. out: the value the chunk returns, or "error: <msg>".
static const char* callLoaded(int rc) {
  if (rc == LUA_OK) rc = lua_pcall(L, 0, 1, 0);
  if (rc != LUA_OK) {
    snprintf(out, sizeof(out), "error: %s", lua_tostring(L, -1));
  } else {
    const char* s = luaL_tolstring(L, -1, nullptr);
    snprintf(out, sizeof(out), "%s", s ? s : "(nil)");
  }
  lua_settop(L, 0);
  return out;
}

// Control: the fork keeps undump, so the default mode runs these bytes.
void test_default_mode_runs_bytecode(void) {
  std::string bin = bytecodeOf("return 7 * 6");
  Chunks c{&bin, 0};
  TEST_ASSERT_EQUAL_STRING("42", callLoaded(lua_load(L, readChunks, &c, "=bin", nullptr)));
}

void test_reader_refuses_bytecode(void) {
  std::string bin = bytecodeOf("return 7 * 6");
  Chunks c{&bin, 0};
  TEST_ASSERT_NOT_NULL(strstr(callLoaded(luaLoadTextReader(L, readChunks, &c, "=bin")),
                              "attempt to load a binary chunk"));
}

void test_reader_runs_text(void) {
  std::string src = "local t = {} for i = 1, 20 do t[#t + 1] = i end return #t";
  Chunks c{&src, 0};
  TEST_ASSERT_EQUAL_STRING("20", callLoaded(luaLoadTextReader(L, readChunks, &c, "=src")));
}

// The string loaders stop at the header NUL, so the old path failed as truncated.
void test_string_refuses_bytecode(void) {
  std::string bin = bytecodeOf("return 7 * 6");
  TEST_ASSERT_NOT_NULL(strstr(callLoaded(luaL_loadstring(L, bin.c_str())), "truncated"));
  TEST_ASSERT_NOT_NULL(strstr(callLoaded(luaLoadTextString(L, bin.c_str())),
                              "attempt to load a binary chunk"));
}

void test_string_runs_text(void) {
  TEST_ASSERT_EQUAL_STRING("ab", callLoaded(luaLoadTextString(L, "return 'a' .. 'b'")));
}

// Same chunk name as luaL_loadstring, so the shell prints the same error.
void test_string_error_matches_loadstring(void) {
  const char* bad = "return 1 +";
  char want[128];
  snprintf(want, sizeof(want), "%s", callLoaded(luaL_loadstring(L, bad)));
  TEST_ASSERT_EQUAL_STRING(want, callLoaded(luaLoadTextString(L, bad)));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fork_openlibs_alone_leaves_name_strings);
  RUN_TEST(test_globals_are_library_tables);
  RUN_TEST(test_function_syntax_calls_work);
  RUN_TEST(test_method_syntax_still_works);
  RUN_TEST(test_loaded_table_matches_global);
  RUN_TEST(test_stock_opener_table_is_stored);
  RUN_TEST(test_default_mode_runs_bytecode);
  RUN_TEST(test_reader_refuses_bytecode);
  RUN_TEST(test_reader_runs_text);
  RUN_TEST(test_string_refuses_bytecode);
  RUN_TEST(test_string_runs_text);
  RUN_TEST(test_string_error_matches_loadstring);
  return UNITY_END();
}
