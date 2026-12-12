// thesada-fw - ScriptEngine.cpp
// Lua 5.3 scripting engine with bindings for Log, EventBus, MQTT, Config.
//
#include <thesada_config.h>
#ifdef ENABLE_SCRIPTENGINE
//
// Scripts on LittleFS:
//   /scripts/main.lua   - runs once at boot (setup tasks, one-time logic)
//   /scripts/rules.lua  - event-driven rules (hot-reloadable via reload())
//
// Lua API:
//   Log.info(msg)                      - log at INFO level (tag: "Lua")
//   Log.warn(msg)                      - log at WARN level
//   Log.error(msg)                     - log at ERROR level
//   EventBus.subscribe(event, func)    - subscribe to named event, func receives a table, false when full
//   MQTT.publish(topic, payload)       - publish a message to MQTT
//   Config.get(key)                    - read config value by dot-notation key
//   Node.restart()                     - reboot the device
//   Node.version()                     - returns FIRMWARE_VERSION string
//   Node.uptime()                      - ms since boot, 64-bit, never wraps
//
// Hot reload:
//   ScriptEngine::reload() bumps generation counter, frees the Lua-owned MQTT
//   slots and EventBus callbacks, destroys Lua state, creates fresh state,
//   re-executes both scripts. Asked for while Lua is on the stack, or from
//   the MQTT reload topic, it is latched and loop() runs it.
//
// SPDX-License-Identifier: GPL-3.0-only

#include "ScriptEngine.h"
#include <Config.h>
#include <EventBus.h>
#include <MQTTClient.h>
#include <OTAUpdate.h>
#include <Log.h>
#include <Shell.h>
#include <SleepManager.h>
#include <ModuleRegistry.h>
#include <Watchdog.h>
#include <boot_wait_policy.h>
#include <lua_timer_policy.h>
#include <lua_mem_policy.h>

#include <esp_timer.h>
#include <esp_heap_caps.h>

#include <LittleFS.h>
#include <WiFi.h>
#include <ArduinoJson.h>

#include "lua_stdlibs.h"
#include "lua_budget_hooks.h"
#include "lua_text_load.h"

static const char* TAG = "Lua";

lua_State* gL = nullptr;
uint32_t ScriptEngine::_generation = 0;
LuaBindingRegistrar ScriptEngine::_registrars[ScriptEngine::MAX_REGISTRARS] = {};
uint8_t ScriptEngine::_registrarCount = 0;

// ---------------------------------------------------------------------------
// Script budget: every call from C into Lua shares one wall-clock budget
// ---------------------------------------------------------------------------

static uint32_t budgetNow() { return millis(); }
static LuaBudgetHost _budget = {{0, 0, 0, false}, budgetNow, Watchdog::feed};

// Time a binding spent blocked is not script time. in: ms. out: none.
void ScriptEngine::creditNative(uint32_t ms) {
  luaBudgetCredit(_budget.budget, ms);
}

// ---------------------------------------------------------------------------
// Lua binding: Log
// ---------------------------------------------------------------------------

// Lua binding: Log.info(msg)
static int lua_log_info(lua_State* L) {
  const char* msg = luaL_checkstring(L, 1);
  Log::info("Lua", msg);
  return 0;
}

// Lua binding: Log.warn(msg)
static int lua_log_warn(lua_State* L) {
  const char* msg = luaL_checkstring(L, 1);
  Log::warn("Lua", msg);
  return 0;
}

// Lua binding: Log.error(msg)
static int lua_log_error(lua_State* L) {
  const char* msg = luaL_checkstring(L, 1);
  Log::error("Lua", msg);
  return 0;
}

static const luaL_Reg logLib[] = {
  {"info",  lua_log_info},
  {"warn",  lua_log_warn},
  {"error", lua_log_error},
  {nullptr, nullptr}
};

// ---------------------------------------------------------------------------
// Lua binding: MQTT
// ---------------------------------------------------------------------------

// Lua binding: MQTT.publish(topic, payload)
// Publish a message to an MQTT topic
static int lua_mqtt_publish(lua_State* L) {
  const char* topic   = luaL_checkstring(L, 1);
  const char* payload = luaL_checkstring(L, 2);
  const uint32_t t0 = millis();
  MQTTClient::publish(topic, payload);
  ScriptEngine::creditNative(millis() - t0);
  return 0;
}

struct MqttArgs {
  const char* topic;
  const char* payload;
};

// Pushes (topic, payload) inside the callback's pcall. in: state, MqttArgs. out: 2.
static int pushMqttArgs(lua_State* L, void* ctx) {
  const MqttArgs* a = static_cast<const MqttArgs*>(ctx);
  lua_pushstring(L, a->topic);
  lua_pushstring(L, a->payload);
  return 2;
}

// Subscribe to an MQTT topic with a Lua callback(topic, payload)
static int lua_mqtt_subscribe(lua_State* L) {
  const char* topic = luaL_checkstring(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  lua_pushvalue(L, 2);
  int ref = luaL_ref(L, LUA_REGISTRYINDEX);
  uint32_t gen = ScriptEngine::generation();

  MQTTClient::subscribe(topic, [ref, gen](const char* topic, const char* payload) {
    if (!gL || ScriptEngine::generation() != gen) return;
    MqttArgs args = {topic, payload};
    if (luaBudgetedRefCall(gL, ref, pushMqttArgs, &args) != LUA_OK) {
      const char* err = lua_tostring(gL, -1);
      Log::kvfe("Lua", "script.callback_error source=mqtt_sub err=\"%.100s\"",
                err ? err : "unknown");
      lua_pop(gL, 1);
    }
  }, MQTT_SUB_OWNER_LUA);

  Log::kvf("Lua", "script.mqtt_subscribed topic=%s", topic);
  return 0;
}

static const luaL_Reg mqttLib[] = {
  {"publish",   lua_mqtt_publish},
  {"subscribe", lua_mqtt_subscribe},
  {nullptr, nullptr}
};

// ---------------------------------------------------------------------------
// Lua binding: Node
// ---------------------------------------------------------------------------

// Timer queue for Node.setTimeout
struct LuaTimer {
  uint64_t fireAt;  // uptime ms, see lua_timer_policy.h
  int callbackRef;  // LUA_NOREF if unused
};
static constexpr int MAX_TIMERS = 8;
static LuaTimer _timers[MAX_TIMERS] = {};

static uint64_t uptimeMs() { return (uint64_t)(esp_timer_get_time() / 1000); }

// Lua binding: Node.setTimeout(ms, callback) - queue a one-shot timer
static int lua_node_setTimeout(lua_State* L) {
  lua_Number ms = luaL_checknumber(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  uint64_t fireAt = 0;
  if (!luaTimerFireAt(uptimeMs(), (double)ms, &fireAt)) {
    Log::kvfw("Lua", "script.timer_refused reason=nan_delay");
    lua_pushboolean(L, false);
    return 1;
  }
  lua_pushvalue(L, 2);
  int ref = luaL_ref(L, LUA_REGISTRYINDEX);

  for (int i = 0; i < MAX_TIMERS; i++) {
    if (_timers[i].callbackRef == LUA_NOREF) {
      _timers[i] = { fireAt, ref };
      lua_pushboolean(L, true);
      return 1;
    }
  }
  luaL_unref(L, LUA_REGISTRYINDEX, ref);
  Log::kvfw("Lua", "script.timer_queue_full max=%d", MAX_TIMERS);
  lua_pushboolean(L, false);
  return 1;
}

// Lua binding: Node.restart() - reboot the device
static int lua_node_restart(lua_State* L) {
  Log::info("Lua", "script.restart_requested");
  delay(100);
  OTAUpdate::plannedRestart();
  return 0;
}

// Lua binding: Node.version() - return firmware version string
static int lua_node_version(lua_State* L) {
  lua_pushstring(L, FIRMWARE_VERSION);
  return 1;
}

// Lua binding: Node.uptime() - ms since boot from the 64-bit esp_timer.
// LUA_32BITS makes it a float: monotonic, its step grows with uptime.
static int lua_node_uptime(lua_State* L) {
  lua_pushnumber(L, (lua_Number)uptimeMs());
  return 1;
}

// Lua binding: Node.ip() - return the WiFi local IP address
static int lua_node_ip(lua_State* L) {
  lua_pushstring(L, WiFi.localIP().toString().c_str());
  return 1;
}

static const luaL_Reg nodeLib[] = {
  {"restart",    lua_node_restart},
  {"version",    lua_node_version},
  {"uptime",     lua_node_uptime},
  {"ip",         lua_node_ip},
  {"setTimeout", lua_node_setTimeout},
  {nullptr, nullptr}
};

// ---------------------------------------------------------------------------
// Lua binding: Config
// ---------------------------------------------------------------------------

// Lua binding: Config.get(key) - read config value by dot-notation key
static int lua_config_get(lua_State* L) {
  const char* key = luaL_checkstring(L, 1);
  JsonObject cfg = Config::get();

  // A key cut to the buffer would look up one path and be classified as another.
  if (!configLookupKeyFits(key)) {
    lua_pushnil(L);
    return 1;
  }
  JsonVariant current = cfg;  // JsonObject implicitly converts to JsonVariant in ArduinoJson v7
  char buf[CONFIG_KEY_MAX];
  strncpy(buf, key, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';

  char* token = strtok(buf, ".");
  while (token != nullptr) {
    if (current.is<JsonObject>()) {
      current = current[token];
    } else if (current.is<JsonArray>()) {
      // Try numeric index for arrays (e.g. "chat_ids.0")
      char* end;
      long idx = strtol(token, &end, 10);
      if (*end == '\0') {
        current = current[(size_t)idx];
      } else {
        lua_pushnil(L);
        return 1;
      }
    } else {
      lua_pushnil(L);
      return 1;
    }
    token = strtok(nullptr, ".");
  }

  if (current.isNull()) {
    lua_pushnil(L);
  } else if (configPathIsSecret(key)) {
    // Native bindings use secrets themselves. A script reads the mask only.
    lua_pushstring(L, configMaskFor(current));
  } else if (current.is<bool>()) {
    lua_pushboolean(L, current.as<bool>());
  } else if (current.is<int>()) {
    lua_pushinteger(L, current.as<int>());
  } else if (current.is<float>()) {
    lua_pushnumber(L, current.as<float>());
  } else if (current.is<const char*>()) {
    lua_pushstring(L, current.as<const char*>());
  } else {
    String json;
    if (!configMaskedNodeText(key, current, json, false)) {
      lua_pushnil(L);
      return 1;
    }
    lua_pushstring(L, json.c_str());
  }
  return 1;
}

static const luaL_Reg configLib[] = {
  {"get", lua_config_get},
  {nullptr, nullptr}
};

// ---------------------------------------------------------------------------
// Lua binding: EventBus
// ---------------------------------------------------------------------------

static void pushJsonVariant(lua_State* L, JsonVariant v);

// Recursively convert an ArduinoJson object to a Lua table on the stack
static void jsonObjectToLuaTable(lua_State* L, JsonObject obj) {
  lua_newtable(L);
  for (JsonPair kv : obj) {
    lua_pushstring(L, kv.key().c_str());
    pushJsonVariant(L, kv.value());
    lua_settable(L, -3);
  }
}

// Any other value as its JSON text. A Lua buffer, not a String: a memory error unwinds by
// longjmp and skips destructors. noinline keeps its 2 KB buffer out of the recursion's frames.
static __attribute__((noinline)) void pushJsonRaw(lua_State* L, JsonVariant v) {
  const size_t n = measureJson(v);
  luaL_Buffer b;
  char* out = luaL_buffinitsize(L, &b, n + 1);
  serializeJson(v, out, n + 1);
  luaL_pushresultsize(&b, n);
}

// One JSON value as its Lua value: arrays and objects as tables at any depth,
// null as nil. Shared by JSON.decode and the EventBus payloads.
static void pushJsonVariant(lua_State* L, JsonVariant v) {
  luaL_checkstack(L, 3, "json nesting");
  if (v.isNull()) {
    lua_pushnil(L);
  } else if (v.is<bool>()) {
    lua_pushboolean(L, v.as<bool>());
  } else if (v.is<long>()) {
    lua_pushinteger(L, v.as<long>());
  } else if (v.is<double>()) {
    lua_pushnumber(L, v.as<double>());
  } else if (v.is<const char*>()) {
    lua_pushstring(L, v.as<const char*>());
  } else if (v.is<JsonObject>()) {
    jsonObjectToLuaTable(L, v.as<JsonObject>());
  } else if (v.is<JsonArray>()) {
    lua_newtable(L);
    lua_Integer idx = 1;
    for (JsonVariant elem : v.as<JsonArray>()) {
      lua_pushinteger(L, idx++);
      pushJsonVariant(L, elem);
      lua_settable(L, -3);
    }
  } else {
    pushJsonRaw(L, v);
  }
}

// Pushes the event table inside the callback's pcall. in: state, JsonObject. out: 1.
static int pushEventArgs(lua_State* L, void* ctx) {
  jsonObjectToLuaTable(L, *static_cast<JsonObject*>(ctx));
  return 1;
}

// Lua binding: EventBus.subscribe(event, callback) - generation-aware
static int lua_eventbus_subscribe(lua_State* L) {
  const char* event = luaL_checkstring(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);

  lua_pushvalue(L, 2);
  int ref = luaL_ref(L, LUA_REGISTRYINDEX);

  uint32_t gen = ScriptEngine::generation();

  const bool added = EventBus::subscribe(event, [gen, ref](JsonObject data) {
    if (gen != ScriptEngine::generation()) return;
    if (gL == nullptr) return;

    if (luaBudgetedRefCall(gL, ref, pushEventArgs, &data) != LUA_OK) {
      const char* err = lua_tostring(gL, -1);
      Log::kvfe("Lua", "script.callback_error source=eventbus err=\"%.100s\"",
                err ? err : "unknown");
      lua_pop(gL, 1);
    }
  }, EVENT_OWNER_LUA);
  if (!added) {
    luaL_unref(L, LUA_REGISTRYINDEX, ref);
    Log::kvfw(TAG, "script.event_subscribe_refused event=%s reason=full max=%u",
              event, (unsigned)EVENT_SUBS_MAX);
    lua_pushboolean(L, 0);
    return 1;
  }

  Log::kvf(TAG, "script.event_subscribed event=%s", event);
  lua_pushboolean(L, 1);
  return 1;
}

static const luaL_Reg eventbusLib[] = {
  {"subscribe", lua_eventbus_subscribe},
  {nullptr, nullptr}
};

// ---------------------------------------------------------------------------
// Lua binding: JSON
// ---------------------------------------------------------------------------

// Parse a JSON string into a Lua table
static int lua_json_decode(lua_State* L) {
  const char* str = luaL_checkstring(L, 1);
  JsonDocument doc;
  if (deserializeJson(doc, str)) {
    lua_pushnil(L);
    return 1;
  }
  if (doc.is<JsonObject>() || doc.is<JsonArray>()) {
    pushJsonVariant(L, doc.as<JsonVariant>());
  } else {
    lua_pushnil(L);
  }
  return 1;
}

static const luaL_Reg jsonLib[] = {
  {"decode", lua_json_decode},
  {nullptr, nullptr}
};

// Display, TFT, and Telegram Lua bindings have moved to their respective
// module .cpp files. They register via ScriptEngine::addBindings() in begin().

// ---------------------------------------------------------------------------
// State management
// ---------------------------------------------------------------------------

// PSRAM first, internal when it is full, under LUA_MEM_CAP. On failure the old block stays.
static LuaMem s_luaMem = {0, 0, 0};
static void* luaPsramAlloc(void* ud, void* ptr, size_t osize, size_t nsize) {
  LuaMem& m = *static_cast<LuaMem*>(ud);
  const size_t oldSize = luaMemOld(ptr, osize);
  if (nsize == 0) {
    free(ptr);
    luaMemBook(m, oldSize, 0);
    return nullptr;
  }
  if (!luaMemFits(m, oldSize, nsize, LUA_MEM_CAP)) {
    // First refusal per state logs at once, the total comes when the state closes.
    if (m.capHits++ == 0) Log::kvfw(TAG, "script.mem_cap used=%u want=%u", (unsigned)m.used, (unsigned)nsize);
    return nullptr;
  }
  void* p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = realloc(ptr, nsize);
  // Lua needs a shrink to succeed: keep the old block.
  if (!p) return (ptr && nsize <= osize) ? ptr : nullptr;
  luaMemBook(m, oldSize, nsize);
  return p;
}

// Unprotected error outside any pcall: log it, then Lua aborts.
static int luaPanic(lua_State* L) {
  const char* msg = lua_tostring(L, -1);
  Log::kvf(TAG, "script.panic msg=\"%s\" mem_used=%u", msg ? msg : "?", (unsigned)s_luaMem.used);
  return 0;
}

// Create a fresh Lua state and register all native bindings
void ScriptEngine::createState() {
  // Clear pending timers from previous state.
  for (int i = 0; i < MAX_TIMERS; i++) _timers[i].callbackRef = LUA_NOREF;

  s_luaMem = {0, 0, 0};
  gL = lua_newstate(luaPsramAlloc, &s_luaMem);
  if (!gL) {
    Log::error(TAG, "script.state_create_failed reason=oom");
    return;
  }
  lua_atpanic(gL, luaPanic);
  // Before any coroutine exists, so every thread inherits it.
  luaBudgetInstall(gL, &_budget);

  luaOpenLibs(gL);

  // Sandbox: nil out dangerous globals. MQTT broker creds =
  // device root, so cli/lua.exec must NOT see io/os/debug/package. Native
  // bindings (Config/MQTT/Telegram/Display/Node/EventBus/JSON) cover all
  // legitimate script needs. The bespoke os.remove injection below is
  // also dropped - fs.rm shell command remains for LittleFS cleanup.
  lua_pushnil(gL); lua_setglobal(gL, "io");
  lua_pushnil(gL); lua_setglobal(gL, "os");
  lua_pushnil(gL); lua_setglobal(gL, "debug");
  lua_pushnil(gL); lua_setglobal(gL, "package");
  lua_pushnil(gL); lua_setglobal(gL, "require");
  lua_pushnil(gL); lua_setglobal(gL, "dofile");
  lua_pushnil(gL); lua_setglobal(gL, "loadfile");
  lua_pushnil(gL); lua_setglobal(gL, "load");
  lua_pushnil(gL); lua_setglobal(gL, "loadstring");

  callAllRegistrars();
  Log::info(TAG, "script.state_created");
}

// Close and free the current Lua state
void ScriptEngine::destroyState() {
  if (gL) {
    if (s_luaMem.capHits || s_luaMem.drift) {
      Log::kvfw(TAG, "script.mem_cap hits=%lu drift=%lu cap=%u", (unsigned long)s_luaMem.capHits,
                (unsigned long)s_luaMem.drift, LUA_MEM_CAP);
    }
    lua_close(gL);
    gL = nullptr;
    Log::info(TAG, "script.state_destroyed");
  }
}

// Register core Lua bindings (Log, MQTT, Node, Config, EventBus, JSON)
void ScriptEngine::registerCoreBindings() {
  if (!gL) return;

  luaL_newlib(gL, logLib);
  lua_setglobal(gL, "Log");

  luaL_newlib(gL, mqttLib);
  lua_setglobal(gL, "MQTT");

  luaL_newlib(gL, nodeLib);
  lua_setglobal(gL, "Node");

  luaL_newlib(gL, configLib);
  lua_setglobal(gL, "Config");

  luaL_newlib(gL, eventbusLib);
  lua_setglobal(gL, "EventBus");

  luaL_newlib(gL, jsonLib);
  lua_setglobal(gL, "JSON");
}

// Register a module's Lua binding function (called in module begin())
void ScriptEngine::addBindings(LuaBindingRegistrar fn) {
  if (_registrarCount >= MAX_REGISTRARS) return;
  _registrars[_registrarCount++] = fn;
}

// Call all registered binding functions (core + module)
void ScriptEngine::callAllRegistrars() {
  registerCoreBindings();
  luaBudgetWrapProtectedCalls(gL);
  for (uint8_t i = 0; i < _registrarCount; i++) {
    if (_registrars[i]) _registrars[i](gL);
  }
}

// Load and execute a Lua script file from LittleFS
bool ScriptEngine::executeFile(const char* path) {
  if (!gL) return false;

  if (!LittleFS.exists(path)) {
    Log::kvf(TAG, "script.file_missing path=%s action=skip", path);
    return false;
  }

  File f = LittleFS.open(path, "r");
  if (!f) {
    Log::kvfe(TAG, "script.file_open_failed path=%s", path);
    return false;
  }

  // Chunked reader for lua_load so the parser never needs the full script
  // contiguously in heap (OOM on WROOM-32 under arduino-esp32 3.x / IDF 5).
  struct Ctx { File* f; char buf[256]; };
  auto reader = [](lua_State*, void* ud, size_t* size) -> const char* {
    Ctx* c = (Ctx*)ud;
    if (!c->f->available()) { *size = 0; return nullptr; }
    *size = c->f->readBytes(c->buf, sizeof(c->buf));
    return *size ? c->buf : nullptr;
  };
  Ctx ctx{&f, {0}};

  // GC existing state before parser peak.
  lua_gc(gL, LUA_GCCOLLECT, 0);

  int result = luaLoadTextReader(gL, reader, &ctx, path);
  f.close();
  if (result == LUA_OK) result = luaBudgetedCall(gL, 0, 0);
  if (result != LUA_OK) {
    const char* err = lua_tostring(gL, -1);
    Log::kvfe(TAG, "script.exec_failed path=%s err=\"%.160s\"",
              path, err ? err : "unknown");
    lua_pop(gL, 1);
    return false;
  }

  Log::kvf(TAG, "script.executed path=%s", path);
  return true;
}

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

// Subscribe the MQTT reload trigger under the current lua.reload_topic / prefix.
static void subscribeReloadTrigger() {
  JsonObject cfg = Config::get();
  const char* customTopic = cfg["lua"]["reload_topic"] | "";
  // subscribe() copies a custom topic and refuses one past MQTT_TOPIC_CAP.
  const char* prefix = cfg["mqtt"]["topic_prefix"] | "thesada/node";
  char topic[MQTT_TOPIC_CAP];
  const char* reloadTopic = *customTopic ? customTopic
      : (MQTTClient::formatTopic(topic, sizeof(topic), "%s/cmd/lua/reload", prefix) ? topic : nullptr);

  if (reloadTopic) MQTTClient::subscribe(reloadTopic, [](const char* topic, const char* payload) {
    Log::info(TAG, "script.reload_trigger source=mqtt");
    ScriptEngine::requestReload();
  });

  Log::kvf(TAG, "script.ready reload_topic=%s", reloadTopic ? reloadTopic : "");
}

// Initialize Lua, run startup scripts, and subscribe to MQTT reload trigger
void ScriptEngine::begin() {
  createState();
  if (!gL) return;

  executeFile("/scripts/main.lua");
  executeFile("/scripts/rules.lua");

  // A core-owned slot, so an MQTT reinit drops it and the hook puts it back.
  subscribeReloadTrigger();
  MQTTClient::onReinit(subscribeReloadTrigger);

  // Register Lua shell commands
  Shell::registerCommand("lua.exec", "Execute inline Lua code",
      [](int argc, char** argv, const ShellOutput& out) {
        if (argc < 2) { out("Usage: lua.exec <code>"); return; }
        extern lua_State* gL;
        if (!gL) { out("Lua state not initialized"); return; }
        int result = luaLoadTextString(gL, argv[1]);  // restFrom 1: code as typed
        if (result == LUA_OK) result = luaBudgetedCall(gL, 0, LUA_MULTRET);
        if (result != LUA_OK) {
          const char* err = lua_tostring(gL, -1);
          char msg[196];
          snprintf(msg, sizeof(msg), "Error: %.180s", err ? err : "unknown");
          Shell::fail(out, msg);
          lua_pop(gL, 1);
        } else {
          if (lua_gettop(gL) > 0) {
            const char* r = lua_tostring(gL, -1);
            if (r) out(r);
            lua_pop(gL, lua_gettop(gL));
          } else {
            out("OK");
          }
        }
      }, 1);

  Shell::registerCommand("lua.load", "Execute a Lua file (/sd/... reads the SD card)",
      [](int argc, char** argv, const ShellOutput& out) {
        if (argc < 2) { out("Usage: lua.load <path>"); return; }
        // argv reaches here from serial, WS, HTTP and the MQTT CLI alike, so
        // it gets the same path policy as every other path-taking command.
        if (!Shell::pathSafe(argv[1])) { out("Invalid path"); return; }
        extern lua_State* gL;
        if (!gL) { out("Lua state not initialized"); return; }
        // Routed like fs.*, after pathSafe: /sd/x.lua reads the card.
        fs::FS* fs = Shell::resolveFS(argv[1]);
        const char* fsPath = Shell::stripPrefix(argv[1]);
        if (!fs->exists(fsPath)) {
          char msg[64];
          snprintf(msg, sizeof(msg), "%s not found", argv[1]);
          out(msg);
          return;
        }
        File f = fs->open(fsPath, "r");
        if (!f) { out("Failed to open file"); return; }
        String script = f.readString();
        f.close();
        int result = luaLoadTextString(gL, script.c_str());
        if (result == LUA_OK) result = luaBudgetedCall(gL, 0, 0);
        if (result != LUA_OK) {
          const char* err = lua_tostring(gL, -1);
          char msg[196];
          snprintf(msg, sizeof(msg), "Error: %.180s", err ? err : "unknown");
          Shell::fail(out, msg);
          lua_pop(gL, 1);
        } else {
          char msg[64];
          snprintf(msg, sizeof(msg), "%s executed", argv[1]);
          out(msg);
        }
      });

  Shell::registerCommand("lua.reload", "Hot-reload Lua scripts",
      [](int argc, char** argv, const ShellOutput& out) {
        if (!ScriptEngine::reload()) {
          out("Lua reload queued, it runs once the running script returns");
          return;
        }
        bool hasMain  = LittleFS.exists("/scripts/main.lua");
        bool hasRules = LittleFS.exists("/scripts/rules.lua");
        char msg[96];
        snprintf(msg, sizeof(msg), "Lua reloaded (main.lua=%s, rules.lua=%s)",
                 hasMain ? "yes" : "no", hasRules ? "yes" : "no");
        out(msg);
      });
}

// Set by a reload asked for while Lua was on the stack, run by loop().
static bool s_reloadPending = false;

bool ScriptEngine::reload() {
  if (luaReloadNow(_budget.budget, &s_reloadPending)) {
    runReload();
    return true;
  }
  Log::info(TAG, "script.reload_deferred reason=lua_running");
  return false;
}

void ScriptEngine::requestReload() {
  if (!luaReloadRequest(SleepManager::shuttingDown(), &s_reloadPending)) {
    Log::kvfw(TAG, "script.reload_refused reason=sleep_shutdown");
  }
}

// Hot-reload scripts by bumping generation and re-creating the Lua state.
// Never with a call into Lua on the stack: lua_close frees that frame.
void ScriptEngine::runReload() {
  Log::info(TAG, "script.reload_start");
  _generation++;
  // The old state's subscriptions go with it: the new scripts register their own.
  MQTTClient::unsubscribeOwner(MQTT_SUB_OWNER_LUA);
  EventBus::unsubscribeOwner(EVENT_OWNER_LUA);

  destroyState();
  createState();
  if (!gL) return;

  executeFile("/scripts/main.lua");
  executeFile("/scripts/rules.lua");

  Log::kvf(TAG, "script.reloaded generation=%lu", _generation);
}

// Return the current script generation counter
uint32_t ScriptEngine::generation() {
  return _generation;
}

// Run a latched reload, then fire any expired Lua timers (Node.setTimeout)
void ScriptEngine::loop() {
  if (luaReloadDue(_budget.budget, &s_reloadPending)) runReload();
  if (!gL) return;
  uint64_t upMs = uptimeMs();

  // Periodic full GC. See LUA_GC_INTERVAL_MS in thesada_config.h for rationale.
#if LUA_GC_INTERVAL_MS > 0
  uint32_t now = millis();
  static uint32_t lastGc = 0;
  if (now - lastGc >= LUA_GC_INTERVAL_MS) {
    lastGc = now;
    lua_gc(gL, LUA_GCCOLLECT, 0);
  }
#endif

  for (int i = 0; i < MAX_TIMERS; i++) {
    if (_timers[i].callbackRef != LUA_NOREF && luaTimerDue(upMs, _timers[i].fireAt)) {
      int ref = _timers[i].callbackRef;
      _timers[i].callbackRef = LUA_NOREF;
      lua_rawgeti(gL, LUA_REGISTRYINDEX, ref);
      if (luaBudgetedCall(gL, 0, 0) != LUA_OK) {
        const char* err = lua_tostring(gL, -1);
        Log::kvfe("Lua", "script.timer_error err=\"%.100s\"",
                  err ? err : "unknown");
        lua_pop(gL, 1);
      }
      luaL_unref(gL, LUA_REGISTRYINDEX, ref);
    }
  }
}

// Module wrapper for self-registration
class ScriptEngineModule : public Module {
public:
  // Delegate to static ScriptEngine::begin
  void begin() override { ScriptEngine::begin(); }
  // Delegate to static ScriptEngine::loop
  void loop() override { ScriptEngine::loop(); }
  // Return module name
  const char* name() override { return "ScriptEngine"; }
  const char* configKey() override { return "lua"; }
  // Check Lua state health
  void selftest(const ShellOutput& out) override {
    extern lua_State* gL;
    if (gL) { out("[PASS] Lua state active"); }
    else { out("[FAIL] Lua state not initialized"); }
  }
};

MODULE_REGISTER(ScriptEngineModule, PRIORITY_SCRIPT)

#endif // ENABLE_SCRIPTENGINE
