// Host tests for lua_budget_hooks.h on the Lua fork the boards link: the
// budget holds in steady state, in coroutines and under pcall.
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lua_budget_hooks.h"
#include "lua_mem_policy.h"

static uint32_t clockMs = 0;
static uint32_t stepMs = 0;  // added on every clock read
static int feeds = 0;
static uint32_t fakeNow() { clockMs += stepMs; return clockMs; }
static void fakeFeed() { feeds++; }

static LuaBudgetHost host;
static lua_State* L = nullptr;
static char msg[160];

// slowSend(credit): blocks 11 s of fake time, given back when credit is true.
static int slowSend(lua_State* S) {
  const uint32_t t0 = clockMs;
  clockMs += 11000;
  if (lua_toboolean(S, 1)) luaBudgetCredit(host.budget, clockMs - t0);
  return 0;
}

// reloadFromBinding(): what a binding that reaches lua.reload sees.
static bool reloadPending = false;
static bool reloadRanInside = true;
static int reloadFromBinding(lua_State*) {
  reloadRanInside = luaReloadNow(host.budget, &reloadPending);
  return 0;
}

void setUp(void) {
  clockMs = 0;
  stepMs = 0;
  feeds = 0;
  host = {{0, 0, 0, false}, fakeNow, fakeFeed};
  L = luaL_newstate();
  luaBudgetInstall(L, &host);
  luaOpenLibs(L);
  luaBudgetWrapProtectedCalls(L);
  lua_register(L, "slowSend", slowSend);
  lua_register(L, "reloadFromBinding", reloadFromBinding);
}

void tearDown(void) {
  lua_close(L);
  L = nullptr;
}

// in: chunk. out: luaBudgetedCall code, its error text in msg.
static int run(const char* code) {
  TEST_ASSERT_EQUAL_INT(LUA_OK, luaL_loadstring(L, code));
  const int rc = luaBudgetedCall(L, 0, 0);
  msg[0] = '\0';
  if (rc != LUA_OK) {
    const char* e = lua_tostring(L, -1);
    snprintf(msg, sizeof(msg), "%s", e ? e : "");
    lua_pop(L, 1);
  }
  TEST_ASSERT_EQUAL_INT(0, lua_gettop(L));
  return rc;
}

static bool globalIsNil(const char* name) {
  const bool nil = lua_getglobal(L, name) == LUA_TNIL;
  lua_pop(L, 1);
  return nil;
}

// Bounded, so a missing hook fails the test instead of hanging it.
#define RUNAWAY "for i = 1, 100000000 do end "

void test_runaway_call_raises(void) {
  stepMs = 1;
  TEST_ASSERT_EQUAL_INT(LUA_ERRRUN, run(RUNAWAY));
  TEST_ASSERT_NOT_NULL(strstr(msg, "script.budget_exceeded"));
  TEST_ASSERT_TRUE(feeds > 1);
  TEST_ASSERT_FALSE(luaBudgetActive(host.budget));
}

void test_call_inside_budget_returns_and_feeds(void) {
  stepMs = 1;
  TEST_ASSERT_EQUAL_INT(LUA_OK, run("for i = 1, 100000 do end"));
  TEST_ASSERT_TRUE(feeds > 1);
}

void test_coroutine_created_after_setup_is_budgeted(void) {
  stepMs = 1;
  TEST_ASSERT_EQUAL_INT(LUA_ERRRUN, run(
      "local co = coroutine.create(function() " RUNAWAY "end) "
      "finished = coroutine.resume(co)"));
  TEST_ASSERT_NOT_NULL(strstr(msg, "script.budget_exceeded"));
  TEST_ASSERT_EQUAL_INT(LUA_TBOOLEAN, lua_getglobal(L, "finished"));
  TEST_ASSERT_FALSE(lua_toboolean(L, -1));
  lua_pop(L, 1);
}

// A coroutine saved by one call runs under the budget of the call resuming it.
void test_saved_coroutine_runs_under_the_resuming_call(void) {
  stepMs = 1;
  TEST_ASSERT_EQUAL_INT(LUA_OK, run(
      "co = coroutine.create(function() coroutine.yield() " RUNAWAY "end) "
      "coroutine.resume(co)"));
  TEST_ASSERT_EQUAL_INT(LUA_ERRRUN, run("coroutine.resume(co)"));
  TEST_ASSERT_NOT_NULL(strstr(msg, "script.budget_exceeded"));
}

void test_pcall_cannot_swallow_the_budget(void) {
  stepMs = 1;
  TEST_ASSERT_EQUAL_INT(LUA_ERRRUN, run(
      "pcall(function() " RUNAWAY "end) survived = true"));
  TEST_ASSERT_TRUE(globalIsNil("survived"));
}

void test_credited_native_time_is_not_script_time(void) {
  TEST_ASSERT_EQUAL_INT(LUA_OK, run("slowSend(true) for i = 1, 5000 do end"));
  TEST_ASSERT_EQUAL_INT(LUA_ERRRUN, run("slowSend(false) for i = 1, 5000 do end"));
  TEST_ASSERT_NOT_NULL(strstr(msg, "script.budget_exceeded"));
}

// Credit stops at LUA_NATIVE_CREDIT_MS, so the seventh 11 s send spends the budget.
void test_loop_of_slow_sends_ends(void) {
  TEST_ASSERT_EQUAL_INT(LUA_ERRRUN, run(
      "for n = 1, 100 do slowSend(true) for i = 1, 2000 do end sends = n end"));
  TEST_ASSERT_EQUAL_INT(LUA_TNUMBER, lua_getglobal(L, "sends"));
  TEST_ASSERT_EQUAL_INT(6, (int)lua_tointeger(L, -1));
  lua_pop(L, 1);
}

// A reload reached from a binding, or a callback nested in one, is latched
// and runs once the outermost call has returned.
void test_reload_from_a_binding_waits_for_the_loop(void) {
  reloadPending = false;
  reloadRanInside = true;
  TEST_ASSERT_EQUAL_INT(LUA_OK, run("pcall(function() reloadFromBinding() end)"));
  TEST_ASSERT_FALSE(reloadRanInside);
  TEST_ASSERT_TRUE(reloadPending);
  TEST_ASSERT_TRUE(luaReloadDue(host.budget, &reloadPending));
  TEST_ASSERT_FALSE(reloadPending);
}

// A state under a byte cap, as the board's allocator books it.
static LuaMem capMem;
static size_t capBytes = (size_t)-1;
static void* cappedAlloc(void* ud, void* ptr, size_t osize, size_t nsize) {
  LuaMem& m = *static_cast<LuaMem*>(ud);
  const size_t oldSize = luaMemOld(ptr, osize);
  if (nsize == 0) {
    free(ptr);
    luaMemBook(m, oldSize, 0);
    return nullptr;
  }
  if (!luaMemFits(m, oldSize, nsize, capBytes)) return nullptr;
  void* p = realloc(ptr, nsize);
  if (!p) return nullptr;
  luaMemBook(m, oldSize, nsize);
  return p;
}

// The board's panic handler returns and Lua aborts. Here it jumps out, so the test sees it.
static jmp_buf panicJmp;
static int panics = 0;
static int panicJump(lua_State*) {
  panics++;
  longjmp(panicJmp, 1);
  return 0;
}

// in: none. out: capped state, ref of a callback that stores its first argument in `got`.
static lua_State* cappedState(int* ref) {
  capMem = {0, 0, 0};
  capBytes = (size_t)-1;
  lua_State* C = lua_newstate(cappedAlloc, &capMem);
  TEST_ASSERT_NOT_NULL(C);
  lua_atpanic(C, panicJump);
  luaBudgetInstall(C, &host);
  luaOpenLibs(C);
  TEST_ASSERT_EQUAL_INT(LUA_OK, luaL_loadstring(C, "return function(a) got = a end"));
  TEST_ASSERT_EQUAL_INT(LUA_OK, lua_pcall(C, 0, 1, 0));
  *ref = luaL_ref(C, LUA_REGISTRYINDEX);
  panics = 0;
  return C;
}

// A long string is a fresh allocation, so it hits the cap.
static int pushBig(lua_State* S, void*) {
  static char big[4096];
  memset(big, 'x', sizeof(big) - 1);
  big[sizeof(big) - 1] = '\0';
  lua_pushstring(S, big);
  return 1;
}

static int pushText(lua_State* S, void* ctx) {
  lua_pushstring(S, static_cast<const char*>(ctx));
  return 1;
}

// Negative control: arguments built outside any pcall reach the panic handler at the cap.
void test_args_outside_pcall_panic_at_the_cap(void) {
  int ref = LUA_NOREF;
  lua_State* C = cappedState(&ref);
  capBytes = capMem.used + 256;
  if (setjmp(panicJmp) == 0) {
    lua_rawgeti(C, LUA_REGISTRYINDEX, ref);
    pushBig(C, nullptr);
    luaBudgetedCall(C, 1, 0);
  }
  TEST_ASSERT_EQUAL_INT(1, panics);
  // A state left by a panic jump is not closed: Lua gives no guarantee for it.
}

// The ref call builds the arguments inside the pcall: a cap refusal is an error code, no panic.
void test_ref_call_reports_the_cap_without_a_panic(void) {
  int ref = LUA_NOREF;
  lua_State* C = cappedState(&ref);
  capBytes = capMem.used + 256;
  int rc = LUA_OK;
  if (setjmp(panicJmp) == 0) rc = luaBudgetedRefCall(C, ref, pushBig, nullptr);
  TEST_ASSERT_EQUAL_INT(0, panics);
  TEST_ASSERT_EQUAL_INT(LUA_ERRMEM, rc);
  TEST_ASSERT_EQUAL_INT(1, lua_gettop(C));
  lua_pop(C, 1);
  capBytes = (size_t)-1;
  TEST_ASSERT_EQUAL_INT(LUA_TNIL, lua_getglobal(C, "got"));
  lua_pop(C, 1);
  TEST_ASSERT_EQUAL_INT(LUA_OK, luaBudgetedRefCall(C, ref, pushText, (void*)"hello"));
  TEST_ASSERT_EQUAL_INT(0, lua_gettop(C));
  TEST_ASSERT_EQUAL_INT(LUA_TSTRING, lua_getglobal(C, "got"));
  TEST_ASSERT_EQUAL_STRING("hello", lua_tostring(C, -1));
  lua_pop(C, 1);
  lua_close(C);
}

// A ref that holds no function is skipped, as the EventBus callback did before.
void test_ref_call_skips_a_non_function(void) {
  lua_pushinteger(L, 7);
  const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
  TEST_ASSERT_EQUAL_INT(LUA_OK, luaBudgetedRefCall(L, ref, pushText, (void*)"x"));
  TEST_ASSERT_EQUAL_INT(0, lua_gettop(L));
}

// A callback error comes back as its code and message, the stack otherwise unchanged.
void test_ref_call_returns_the_callback_error(void) {
  TEST_ASSERT_EQUAL_INT(LUA_OK, luaL_loadstring(L, "return function(a) error('boom ' .. a) end"));
  TEST_ASSERT_EQUAL_INT(LUA_OK, lua_pcall(L, 0, 1, 0));
  const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
  TEST_ASSERT_EQUAL_INT(LUA_ERRRUN, luaBudgetedRefCall(L, ref, pushText, (void*)"now"));
  TEST_ASSERT_EQUAL_INT(1, lua_gettop(L));
  TEST_ASSERT_NOT_NULL(strstr(lua_tostring(L, -1), "boom now"));
  lua_pop(L, 1);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_reload_from_a_binding_waits_for_the_loop);
  RUN_TEST(test_runaway_call_raises);
  RUN_TEST(test_call_inside_budget_returns_and_feeds);
  RUN_TEST(test_coroutine_created_after_setup_is_budgeted);
  RUN_TEST(test_saved_coroutine_runs_under_the_resuming_call);
  RUN_TEST(test_pcall_cannot_swallow_the_budget);
  RUN_TEST(test_credited_native_time_is_not_script_time);
  RUN_TEST(test_loop_of_slow_sends_ends);
  RUN_TEST(test_args_outside_pcall_panic_at_the_cap);
  RUN_TEST(test_ref_call_reports_the_cap_without_a_panic);
  RUN_TEST(test_ref_call_skips_a_non_function);
  RUN_TEST(test_ref_call_returns_the_callback_error);
  return UNITY_END();
}
