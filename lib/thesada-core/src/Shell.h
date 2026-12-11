// thesada-fw - Shell.h
// Interactive CLI shell shared by the serial and WebSocket transports.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "psram_static.h"
#include <Arduino.h>
#include <functional>
#include "shell_mode_policy.h"
#include "shell_line_policy.h"

namespace fs { class FS; }

// Sink for command output; one call per line. Each transport supplies its own.
using ShellOutput = std::function<void(const char* line)>;

// Deferred main-loop work for transports whose payload the line-based parser
// would mangle (binary frames, multi-step responses). Captures own their state.
using DeferredFn = std::function<void()>;

using ShellCommand = std::function<void(int argc, char** argv, const ShellOutput& out)>;

// Result of Shell::writeChecked and Shell::writeRouted. The CONFIG_ values are
// refusals on the live config file with nothing written.
enum FsWrite {
  FS_WRITE_OK,
  FS_WRITE_OPEN_FAILED,
  FS_WRITE_SHORT,
  FS_WRITE_CONFIG_APPEND,
  FS_WRITE_CONFIG_NOT_OBJECT,
};

// Disk-usage probe a module supplies for its mount; fs::FS has no byte counts
// (subclass-specific). Returns bytes, 0 = empty / not mounted.
using FSDfFn = uint64_t(*)();

struct ShellEntry {
  const char* name;
  const char* help;
  ShellCommand handler;
  int restFrom;  // >0: argv[restFrom] is the raw rest of the line
};

class Shell {
public:
  // Call once at boot, after all core classes are initialized.
  static void begin();

  // shell.mode from config, resolved once on first use. Read before
  // Shell::begin() by MQTTClient::begin(), so it cannot live in begin().
  static ShellMode mode();

  // Run a line on the caller's task. AsyncTCP and PubSubClient callbacks MUST enqueue() (stack).
  // One console line may nest while a command blocks (SHELL_NEST_MAX). out: Failed on refusal or fail().
  static ShellResult execute(const char* line, const ShellOutput& out);

  // Print msg and mark the running command failed (transport replies ok:false).
  // Outside execute() it only prints. in: output callback, message. out: none.
  static void fail(const ShellOutput& out, const char* msg);

  // Stage a line for the main-loop drain, from any task. Too long for DEFERRED_LINE_LEN is refused,
  // never clipped. sink fires per output line. out: false if the ring is full ("shell busy") or too long.
  static bool enqueue(const char* line, ShellOutput sink);

  // Stage a callable for the main-loop drain, for payloads that are not a command line.
  // The callable owns its captures. in: callable. out: false if the ring is full.
  static bool enqueueDeferred(DeferredFn fn);

  // Drain at most one staged command on the main-loop task (full stack), one per call so a long
  // command does not starve other work. in: none. out: none.
  static void loop();

  // Register a command. restFrom > 0 hands the handler argv[restFrom] as the raw rest of the line.
  static void registerCommand(const char* name, const char* help, ShellCommand handler,
                              int restFrom = 0);

  // Map a mount prefix (leading '/', no trailing '/') to a filesystem. "/sd" routes "/sd/log" there as
  // "/log", unmatched paths go to LittleFS. in: prefix, fs. out: false if the table is full.
  static bool registerFS(const char* prefix, fs::FS* fs);

  // registerFS plus df wrappers, since fs::FS has no byte counts. nullptr acts as the 2-arg form.
  // in: prefix, fs, used-bytes fn, total-bytes fn. out: true if registered.
  static bool registerFS(const char* prefix, fs::FS* fs, FSDfFn dfUsed, FSDfFn dfTotal);

  // Print one `[MOUNT] <prefix>` line per registered mount (bare `fs.ls` appends these).
  // in: output callback. out: none.
  static void listMounts(const ShellOutput& out);

  // Print a df line per mount with dfUsed/dfTotal. A member so it reaches the private registry.
  // in: output callback. out: none.
  static void printRegisteredDf(const ShellOutput& out);

  // in: absolute path. out: backing filesystem, LittleFS for unmatched paths, never nullptr.
  static fs::FS* resolveFS(const char* path);

  // Strip a registered mount prefix (exact "/sd" maps to "/"), unmatched paths unchanged.
  // The result may point into the input or a literal: never modify it. in: absolute path. out: FS path.
  static const char* stripPrefix(const char* path);

  // in: onDisk non-null. Writes or appends len bytes, then reads the size back (littlefs commits in close()).
  // out: OPEN_FAILED if open fails, OK only when write() and growth both equal len, *onDisk = growth.
  static FsWrite writeChecked(fs::FS* fs, const char* path, bool append,
                              const uint8_t* data, size_t len, size_t* onDisk);

  // fs.write / fs.append on every transport. The live config file goes whole through Config::writeRaw.
  // in: as writeChecked. out: as writeChecked, or a CONFIG_ refusal.
  static FsWrite writeRouted(fs::FS* fs, const char* path, bool append,
                             const uint8_t* data, size_t len, size_t* onDisk);

  // in: a writeRouted result. out: the reply line for a refusal, else nullptr.
  static const char* fsWriteRefusal(FsWrite w);

  // Single policy every path-taking transport MUST call before any FS call: reject empty, no leading '/',
  // ".." and "//". in: null-terminated path. out: true if safe to pass to FS.
  static bool pathSafe(const char* path);

  // Print every registered command name. in: output callback. out: none.
  static void listCommands(const ShellOutput& out);

  // Empty filter prints category buckets (first '.' of the name) plus ungrouped commands, a filter
  // like "cell" prints each match with its help. in: filter, output callback. out: none.
  static void printHelp(const char* filter, const ShellOutput& out);

  // Read Serial and run complete lines. Safe from main loop and blocking inner loops (cellular connect).
  // Only the task that ran begin() pumps, any other returns at once.
  static void pumpConsole();

  static constexpr int MAX_COMMANDS = 60;

  // Deferred-ring depth for serial + WS + MQTT CLI bursts. Raise if "shell busy" shows up in normal use.
  static constexpr int DEFERRED_RING_SIZE = 4;
  static constexpr int DEFERRED_LINE_LEN  = 256;

private:
  static void registerBuiltins();

  static ShellEntry _commands[MAX_COMMANDS];
  static int _commandCount;
  // One parse buffer and fail flag per nesting level (shellParseSlot).
  static PsramArray<char[SHELL_LINE_MAX], SHELL_NEST_MAX> _parseBuf;
  static bool _failed[SHELL_NEST_MAX];
  static int  _depth;

  // FS mount registry, walked in registration order by resolveFS.
  static constexpr int FS_MOUNTS_MAX = 4;
  struct FSMount {
    const char* prefix;
    size_t      prefixLen;
    fs::FS*     fs;
    FSDfFn      dfUsed;   // nullptr = no df support for this mount
    FSDfFn      dfTotal;  // nullptr = no df support for this mount
  };
  static FSMount _fsMounts[FS_MOUNTS_MAX];
  static int     _fsMountCount;

  // Deferred ring. `active` marks a slot in use. A brief portMUX keeps indices and flags consistent
  // against AsyncTCP and PubSubClient enqueues.
  enum class SlotMode : uint8_t { Empty, Shell, Handler };

  struct DeferredSlot {
    SlotMode    mode;
    char        line[DEFERRED_LINE_LEN];   // mode=Shell: command line
    ShellOutput sink;                       // mode=Shell: per-line output
    DeferredFn  fn;                         // mode=Handler: callable
    bool        active;
  };
  static DeferredSlot _ring[DEFERRED_RING_SIZE];
  static uint8_t      _ringHead;
  static uint8_t      _ringTail;
};
